use super::*;

pub(in crate::passes) fn lower_write(
    ctx: &mut Ctx,
    name: &str,
    args: &[Word],
    v4: Word,
) -> Result<Vec<Instruction>, String> {
    if args.len() < 3 {
        return Err("air.write_texture missing image/coord/texel".into());
    }
    let (dim, arrayed) = intrinsic_texture_shape(name)
        .ok_or_else(|| format!("unsupported air.write_texture intrinsic shape: {name}"))?;
    let mut img = resolve_image_value(ctx, args[0]);
    if !image_is_storage(ctx, img) {
        if let Some(storage_img) =
            recovered_image_for_private_operand(ctx, img, name, ImageOperandUse::Storage)
        {
            img = storage_img;
        } else if texture_operand_is_absent(ctx, img) {
            return lower_absent_texture_write(ctx);
        } else {
            return Err(format!(
                "air.write_texture on non-storage image id {img} ({})",
                describe_value(ctx, img)
            ));
        }
    }
    ctx.require_runtime_storage_image_use(img, RuntimeStorageImageUse::Write)?;
    let mut out = vec![];
    let (_, _, comp) = image_shape_or_recorded(ctx, img);
    if crate::env_vars::tex_dbg() {
        let tys: Vec<String> = args
            .iter()
            .map(|a| {
                value_result_type(ctx, *a)
                    .and_then(|t| type_def_of(ctx, t))
                    .map(|d| format!("{}:{:?}", a, d.class.opcode))
                    .unwrap_or_else(|| format!("{a}:?"))
            })
            .collect();
        eprintln!("WRITE-TEX img {img} dim {dim:?} arrayed {arrayed} args {tys:?}");
    }
    // a tile function's write to a multisampled attachment (native/tile_imageblock.rs): air.write_texture_2d_ms(image, coord, sample, texel)
    let ms_write = name.contains("_2d_ms") && !arrayed && args.len() >= 4;
    let (coord, layer, texel) = if ms_write {
        (args[1], None, args[3])
    } else if dim == Dim::DimCube && arrayed {
        if args.len() < 5 {
            return Err("air.write_texture cube array write missing face/slice/texel".into());
        }
        let layer = combine_cube_array_layer(
            ctx,
            args[2],
            args[3],
            &mut out,
            "air.write_texture cube array layer",
        )?;
        (args[1], Some(layer), args[4])
    } else if dim == Dim::DimCube && !arrayed {
        if args.len() < 4 {
            return Err("air.write_texture cube write missing face/texel".into());
        }
        (args[1], Some(args[2]), args[3])
    } else if arrayed {
        if args.len() < 4 {
            return Err("air.write_texture array write missing layer/texel".into());
        }
        (args[1], Some(args[2]), args[3])
    } else {
        (args[1], None, args[2])
    };

    let coord32 = build_fetch_coord(ctx, dim, arrayed, coord, layer, &mut out)?;
    // the level, before the access operand (a texture buffer and a multisampled texture have one level)
    if !ms_write && dim != Dim::DimBuffer && args.len() >= 5 {
        if let Some(level_img) = storage_level_image(ctx, img, args[args.len() - 2], &mut out)? {
            img = level_img;
        }
    }

    let texel32 = match comp {
        crate::passes::ImageComp::Float => match vector_shape(ctx, texel) {
            Some((elem, 4)) if is_float_width(ctx, elem, 32) => texel,
            Some((elem, 4)) if is_float_width(ctx, elem, 16) => {
                let t = ctx.module.fresh_id();
                out.push(Instruction::new(
                    Op::FConvert,
                    Some(v4),
                    Some(t),
                    vec![Operand::IdRef(texel)],
                ));
                t
            }
            _ => {
                let ty = value_result_type(ctx, texel);
                let ty_def = ty
                    .and_then(|t| crate::passes::value_queries::type_def_of(ctx, t))
                    .map(|d| format!("{:?} {:?}", d.class.opcode, d.operands));
                let elem_def = vector_shape(ctx, texel)
                    .and_then(|(e, _)| crate::passes::value_queries::type_def_of(ctx, e))
                    .map(|d| format!("{:?} {:?}", d.class.opcode, d.operands));
                return Err(format!(
                    "air.write_texture: unsupported texel shape id {texel} type {ty:?} = {ty_def:?} elem {elem_def:?} ({})",
                    describe_value(ctx, texel)
                ));
            }
        },
        crate::passes::ImageComp::Uint | crate::passes::ImageComp::Sint => {
            let texel_ty = value_result_type(ctx, texel)
                .ok_or("air.write_texture: integer texel has no result type")?;
            if !matches!(resolve::integer_shape(ctx, texel_ty), Some((_bits, 4))) {
                return Err("air.write_texture: unsupported integer texel shape".into());
            }
            let target_ty = match comp {
                crate::passes::ImageComp::Uint => ctx.ty_vec_uint(4),
                crate::passes::ImageComp::Sint => ctx.ty_vec_sint(4),
                crate::passes::ImageComp::Float => {
                    return Err("air.write_texture: Float comp in the integer texel path".into())
                }
            };
            coerce_same_shape_integer(ctx, &mut out, texel, texel_ty, target_ty)?
        }
    };

    let texel32 = preserve_defined_texel_lanes(ctx, &mut out, img, coord32, texel, texel32)?;

    let mut operands = vec![
        Operand::IdRef(img),
        Operand::IdRef(coord32),
        Operand::IdRef(texel32),
    ];
    if ms_write {
        operands.push(Operand::ImageOperands(spirv::ImageOperands::SAMPLE));
        operands.push(Operand::IdRef(args[2]));
    }
    out.push(Instruction::new(Op::ImageWrite, None, None, operands));
    Ok(out)
}

fn preserve_defined_texel_lanes(
    ctx: &mut Ctx,
    out: &mut Vec<Instruction>,
    img: Word,
    coord32: Word,
    source_texel: Word,
    write_texel: Word,
) -> Result<Word, String> {
    let undefined = (0..4)
        .map(|lane| texel_lane_is_statically_undef(ctx, out, source_texel, lane))
        .collect::<Vec<_>>();
    if undefined.iter().all(|is_undef| !*is_undef) {
        return Ok(write_texel);
    }

    let Some(write_ty) = pending_or_module_result_type(ctx, out, write_texel) else {
        return Ok(write_texel);
    };
    let lane_ty = element_type(ctx, write_ty);
    let current = ctx.module.fresh_id();
    ctx.require_runtime_storage_image_use(img, RuntimeStorageImageUse::Read)?;
    out.push(Instruction::new(
        Op::ImageRead,
        Some(write_ty),
        Some(current),
        vec![Operand::IdRef(img), Operand::IdRef(coord32)],
    ));

    let mut merged = current;
    for (lane, is_undef) in undefined.into_iter().enumerate() {
        if is_undef {
            continue;
        }
        let lane_value = ctx.module.fresh_id();
        out.push(Instruction::new(
            Op::CompositeExtract,
            Some(lane_ty),
            Some(lane_value),
            vec![
                Operand::IdRef(write_texel),
                Operand::LiteralBit32(lane as u32),
            ],
        ));
        let next = ctx.module.fresh_id();
        out.push(Instruction::new(
            Op::CompositeInsert,
            Some(write_ty),
            Some(next),
            vec![
                Operand::IdRef(lane_value),
                Operand::IdRef(merged),
                Operand::LiteralBit32(lane as u32),
            ],
        ));
        merged = next;
    }
    Ok(merged)
}

fn pending_or_module_result_type(ctx: &Ctx, pending: &[Instruction], value: Word) -> Option<Word> {
    pending
        .iter()
        .rev()
        .find(|inst| inst.result_id == Some(value))
        .and_then(|inst| inst.result_type)
        .or_else(|| value_result_type(ctx, value))
}

fn texel_lane_is_statically_undef(
    ctx: &Ctx,
    pending: &[Instruction],
    value: Word,
    lane: usize,
) -> bool {
    let Some(inst) = pending
        .iter()
        .rev()
        .find(|inst| inst.result_id == Some(value))
        .or_else(|| value_inst(ctx, value))
    else {
        return false;
    };
    match inst.class.opcode {
        Op::Undef => true,
        Op::CompositeConstruct => inst
            .operands
            .get(lane)
            .and_then(|operand| match operand {
                Operand::IdRef(id) => Some(texel_lane_is_statically_undef(ctx, pending, *id, 0)),
                _ => None,
            })
            .unwrap_or(false),
        Op::CompositeInsert => {
            let inserted = inst.operands.first().and_then(|operand| match operand {
                Operand::IdRef(id) => Some(*id),
                _ => None,
            });
            let base = inst.operands.get(1).and_then(|operand| match operand {
                Operand::IdRef(id) => Some(*id),
                _ => None,
            });
            let target_lane = inst.operands.get(2).and_then(|operand| match operand {
                Operand::LiteralBit32(index) => Some(*index as usize),
                _ => None,
            });
            if target_lane == Some(lane) {
                inserted
                    .map(|id| texel_lane_is_statically_undef(ctx, pending, id, 0))
                    .unwrap_or(false)
            } else {
                base.map(|id| texel_lane_is_statically_undef(ctx, pending, id, lane))
                    .unwrap_or(false)
            }
        }
        Op::CopyObject | Op::UConvert | Op::SConvert | Op::FConvert | Op::Bitcast => inst
            .operands
            .first()
            .and_then(|operand| match operand {
                Operand::IdRef(id) => Some(texel_lane_is_statically_undef(ctx, pending, *id, lane)),
                _ => None,
            })
            .unwrap_or(false),
        _ => false,
    }
}

pub(in crate::passes) fn lower_read(
    ctx: &mut Ctx,
    name: &str,
    res: Option<Word>,
    rty: Option<Word>,
    args: &[Word],
    v4: Word,
) -> Result<Vec<Instruction>, String> {
    let (res, rty) = match (res, rty) {
        (Some(r), Some(t)) => (r, t),
        _ => return Err("air.read_texture has no result".into()),
    };
    if args.len() < 2 {
        return Err("air.read_texture missing texture/coord".into());
    }
    let mut img = resolve_image_value(ctx, args[0]);
    if texture_operand_is_absent(ctx, img) {
        if let Some(sampled_img) =
            recovered_image_for_private_operand(ctx, img, name, ImageOperandUse::Sampled)
        {
            img = sampled_img;
        } else {
            return lower_null_texture_result(ctx, res, rty);
        }
    }
    if image_is_storage(ctx, img) {
        ctx.require_runtime_storage_image_use(img, RuntimeStorageImageUse::Read)?;
    }
    let (dim, arrayed) = ctx
        .image_dims
        .get(&img)
        .copied()
        .unwrap_or((Dim::Dim2D, false));
    let cube = dim == Dim::DimCube && !arrayed;
    let cube_array = dim == Dim::DimCube && arrayed;
    if cube_array && !image_is_storage(ctx, img) {
        return Err("air.read_texture on a sampled cube array texture is unsupported".into());
    }
    let (coord, layer, lod, slice) = if cube_array {
        let base = if value_is_int_or_intvec(ctx, args[1]) {
            1
        } else {
            2
        };
        let lod_at = if base == 2 && args.len() >= 8 {
            base + 4
        } else {
            base + 3
        };
        (
            *args.get(base).ok_or("air.read_texture missing coord")?,
            args.get(base + 1).copied(),
            args.get(lod_at).copied(),
            Some(
                *args
                    .get(base + 2)
                    .ok_or("air.read_texture cube array read missing slice")?,
            ),
        )
    } else {
        let (coord, layer, lod) = read_operands(ctx, args, arrayed, cube)?;
        (coord, layer, lod, None)
    };
    let mut out = vec![];
    let layer = match (layer, slice) {
        (Some(face), Some(slice)) => Some(combine_cube_array_layer(
            ctx,
            face,
            slice,
            &mut out,
            "air.read_texture cube array layer",
        )?),
        (layer, _) => layer,
    };
    let fetch_v4 = image_fetch_v4(ctx, img, v4);
    let color = ctx.module.fresh_id();
    if cube && !image_is_storage(ctx, img) {
        let face = layer.ok_or("air.read_texture cube read missing face")?;
        let sampler_arg = (!value_is_int_or_intvec(ctx, args[1])).then_some(args[1]);
        cube_fetch_as_center_sample(
            ctx,
            &mut out,
            img,
            coord,
            face,
            lod,
            fetch_v4,
            color,
            sampler_arg,
        )?;
    } else {
        let coord32 = build_fetch_coord(ctx, dim, arrayed, coord, layer, &mut out)?;
        read_rest(ctx, &mut out, img, dim, coord32, lod, fetch_v4, color)?;
    }
    finish_read(ctx, out, res, rty, v4, fetch_v4, color)
}

/// The (coord, layer, lod) operands of every non-cube-array `air.read_texture` shape.
fn read_operands(
    ctx: &Ctx,
    args: &[Word],
    arrayed: bool,
    cube: bool,
) -> Result<(Word, Option<Word>, Option<Word>), String> {
    Ok(if value_is_int_or_intvec(ctx, args[1]) {
        if arrayed || cube {
            (args[1], args.get(2).copied(), args.get(3).copied())
        } else {
            (args[1], None, args.get(2).copied())
        }
    } else if arrayed || cube {
        let lod_idx = if args.len() >= 7 { 5 } else { 4 };
        (
            *args.get(2).ok_or("air.read_texture missing coord")?,
            args.get(3).copied(),
            args.get(lod_idx).copied(),
        )
    } else if args.len() == 5 {
        (
            *args.get(2).ok_or("air.read_texture missing coord")?,
            None,
            args.get(3).copied(),
        )
    } else {
        (
            *args.get(2).ok_or("air.read_texture missing coord")?,
            None,
            args.get(4).copied(),
        )
    })
}

/// Emits the OpImageRead / OpImageFetch of a read whose coordinate is already combined.
#[allow(clippy::too_many_arguments)]
fn read_rest(
    ctx: &mut Ctx,
    out: &mut Vec<Instruction>,
    img: Word,
    dim: Dim,
    coord32: Word,
    lod: Option<Word>,
    fetch_v4: Word,
    color: Word,
) -> Result<(), String> {
    let lod32 = match lod {
        Some(lod) => Some(coerce_image_coord32(ctx, lod, out, "air.read_texture lod")?),
        None => None,
    };
    let mut ops = vec![Operand::IdRef(img), Operand::IdRef(coord32)];
    let op = if image_is_storage(ctx, img) {
        // a multisampled storage image (a tile function's attachment) is read at one sample
        if image_value_is_multisampled(ctx, img) {
            if let Some(sample) = lod32 {
                ops.push(Operand::ImageOperands(spirv::ImageOperands::SAMPLE));
                ops.push(Operand::IdRef(sample));
            }
        }
        Op::ImageRead
    } else {
        if image_value_is_multisampled(ctx, img) {
            if let Some(sample) = lod32 {
                ops.push(Operand::ImageOperands(spirv::ImageOperands::SAMPLE));
                ops.push(Operand::IdRef(sample));
            }
        } else if dim != Dim::DimBuffer {
            if let Some(lod) = lod32 {
                ops.push(Operand::ImageOperands(spirv::ImageOperands::LOD));
                ops.push(Operand::IdRef(lod));
            }
        }
        Op::ImageFetch
    };
    out.push(Instruction::new(op, Some(fetch_v4), Some(color), ops));
    Ok(())
}

/// Converts the fetched v4 into the intrinsic result shape (struct, half vector, integer, or v4).
fn finish_read(
    ctx: &mut Ctx,
    mut out: Vec<Instruction>,
    res: Word,
    rty: Word,
    v4: Word,
    fetch_v4: Word,
    color: Word,
) -> Result<Vec<Instruction>, String> {
    let rdef = type_def_of(ctx, rty);
    let is_struct = rdef
        .as_ref()
        .map(|d| d.class.opcode == Op::TypeStruct)
        .unwrap_or(false);
    if is_struct {
        let member0 = rdef
            .as_ref()
            .and_then(|d| d.operands.first())
            .and_then(|o| match o {
                Operand::IdRef(m) => Some(*m),
                _ => None,
            });
        let c = match member0 {
            Some(m) if m != v4 && is_half_vector(ctx, m) => {
                let cc = ctx.module.fresh_id();
                out.push(Instruction::new(
                    Op::FConvert,
                    Some(m),
                    Some(cc),
                    vec![Operand::IdRef(color)],
                ));
                cc
            }
            Some(m) => coerce_same_shape_integer(ctx, &mut out, color, fetch_v4, m)?,
            _ => color,
        };
        let i8u = ctx.ty_int8();
        let undef8 = ctx.module.fresh_id();
        out.push(Instruction::new(Op::Undef, Some(i8u), Some(undef8), vec![]));
        out.push(Instruction::new(
            Op::CompositeConstruct,
            Some(rty),
            Some(res),
            vec![Operand::IdRef(c), Operand::IdRef(undef8)],
        ));
    } else if rty != v4 && is_half_vector(ctx, rty) {
        out.push(Instruction::new(
            Op::FConvert,
            Some(rty),
            Some(res),
            vec![Operand::IdRef(color)],
        ));
    } else if resolve::integer_shape(ctx, rty).is_some() {
        let c = coerce_same_shape_integer(ctx, &mut out, color, fetch_v4, rty)?;
        out.push(Instruction::new(
            Op::CopyObject,
            Some(rty),
            Some(res),
            vec![Operand::IdRef(c)],
        ));
    } else {
        out.push(Instruction::new(
            Op::CopyObject,
            Some(rty),
            Some(res),
            vec![Operand::IdRef(color)],
        ));
    }
    Ok(out)
}

pub(in crate::passes) fn lower_read_depth(
    ctx: &mut Ctx,
    name: &str,
    res: Option<Word>,
    rty: Option<Word>,
    args: &[Word],
    v4: Word,
) -> Result<Vec<Instruction>, String> {
    let (res, rty) = match (res, rty) {
        (Some(r), Some(t)) => (r, t),
        _ => return Err("air.read_depth has no result".into()),
    };
    if args.len() < 3 {
        return Err("air.read_depth missing texture/coord".into());
    }
    let mut img = resolve_image_value(ctx, args[0]);
    if texture_operand_is_absent(ctx, img) {
        if let Some(sampled_img) =
            recovered_image_for_private_operand(ctx, img, name, ImageOperandUse::Sampled)
        {
            img = sampled_img;
        } else {
            return lower_null_texture_result(ctx, res, rty);
        }
    }
    let (dim, arrayed) = ctx
        .image_dims
        .get(&img)
        .copied()
        .unwrap_or((Dim::Dim2D, false));
    let comp = ctx
        .image_comp
        .get(&img)
        .copied()
        .unwrap_or(crate::passes::ImageComp::Float);
    if comp != crate::passes::ImageComp::Float {
        return Err("air.read_depth on non-float texture".into());
    }

    let (coord, layer, lod) = if value_is_int_or_intvec(ctx, args[1]) {
        let coord_idx = if vector_shape(ctx, args[1]).is_none()
            && args
                .get(2)
                .is_some_and(|coord| vector_shape(ctx, *coord).is_some())
        {
            2
        } else {
            1
        };
        let coord = *args.get(coord_idx).ok_or("air.read_depth missing coord")?;
        if arrayed {
            (
                coord,
                args.get(coord_idx + 1).copied(),
                args.get(coord_idx + 2).copied(),
            )
        } else {
            (coord, None, args.get(coord_idx + 1).copied())
        }
    } else {
        let coord = *args.get(3).ok_or("air.read_depth missing coord")?;
        if arrayed {
            (
                coord,
                args.get(4).copied(),
                args.get(if args.len() >= 8 { 6 } else { 5 }).copied(),
            )
        } else {
            (
                coord,
                None,
                args.get(if args.len() >= 7 { 5 } else { 4 }).copied(),
            )
        }
    };
    let mut out = vec![];
    let coord32 = build_fetch_coord(ctx, dim, arrayed, coord, layer, &mut out)?;
    let lod32 = match lod {
        Some(lod) => Some(coerce_image_coord32(
            ctx,
            lod,
            &mut out,
            "air.read_depth lod",
        )?),
        None => None,
    };
    let color = ctx.module.fresh_id();
    let mut ops = vec![Operand::IdRef(img), Operand::IdRef(coord32)];
    if image_value_is_multisampled(ctx, img) {
        let sample = lod.ok_or("air.read_depth multisample read missing sample index")?;
        let sample32 = coerce_image_coord32(ctx, sample, &mut out, "air.read_depth sample")?;
        ops.push(Operand::ImageOperands(spirv::ImageOperands::SAMPLE));
        ops.push(Operand::IdRef(sample32));
    } else if let Some(lod) = lod32 {
        ops.push(Operand::ImageOperands(spirv::ImageOperands::LOD));
        ops.push(Operand::IdRef(lod));
    }
    out.push(Instruction::new(Op::ImageFetch, Some(v4), Some(color), ops));
    let depth = ctx.module.fresh_id();
    out.push(Instruction::new(
        Op::CompositeExtract,
        Some(ctx.ty_float()),
        Some(depth),
        vec![Operand::IdRef(color), Operand::LiteralBit32(0)],
    ));

    let rdef = type_def_of(ctx, rty);
    let is_struct = rdef
        .as_ref()
        .map(|d| d.class.opcode == Op::TypeStruct)
        .unwrap_or(false);
    if is_struct {
        let i8u = ctx.ty_int8();
        let undef8 = ctx.module.fresh_id();
        out.push(Instruction::new(Op::Undef, Some(i8u), Some(undef8), vec![]));
        out.push(Instruction::new(
            Op::CompositeConstruct,
            Some(rty),
            Some(res),
            vec![Operand::IdRef(depth), Operand::IdRef(undef8)],
        ));
    } else {
        out.push(Instruction::new(
            Op::CopyObject,
            Some(rty),
            Some(res),
            vec![Operand::IdRef(depth)],
        ));
    }
    Ok(out)
}

/// Whether a write's level operand is 0: the constant 0, or undefined (Metal's default level is the constant 0).
fn level_operand_is_zero(ctx: &Ctx, lod: Word) -> bool {
    ctx.module
        .types_global_values
        .iter()
        .chain(ctx.new_globals.iter())
        .find(|inst| inst.result_id == Some(lod))
        .is_some_and(|inst| match (inst.class.opcode, inst.operands.first()) {
            (Op::Constant, Some(Operand::LiteralBit32(v))) => *v == 0,
            (Op::Constant, Some(Operand::LiteralBit64(v))) => *v == 0,
            (Op::ConstantNull | Op::Undef, _) => true,
            _ => false,
        })
}

/// A write at a level other than 0 to a storage texture argument [[texture(n)]] (n < 128), with the plugin's level
/// views (TransformOptions::storage_level_views): the image written is the storage heap's element (set 2, binding 2,
/// of the argument's image type) at the slot the per-draw table's entry 64 + n gives for that level, lo being its low
/// 32 bits and hi its high 32 bits: level 0 at lo & 0x1ffff (whose storage descriptor is the bound storage view, as a
/// written texture array's element reads it), level L >= 1 at (hi & 0x1ffff) + L - 1 while L - 1 < hi >> 24 (the
/// levels after the first the plugin made views of), any other at 0 (the typed dummy: the write is dropped). The level
/// is zero-extended to 32 bits. None (the bound view is written, as before) without the level views, for a level that
/// is the constant 0, or for an image that is not such an argument (an array element, an argument buffer's).
pub(in crate::passes) fn storage_level_image(
    ctx: &mut Ctx,
    img: Word,
    lod: Word,
    out: &mut Vec<Instruction>,
) -> Result<Option<Word>, String> {
    if !ctx.storage_level_views || level_operand_is_zero(ctx, lod) {
        return Ok(None);
    }
    let Some(&(index, image_ty)) = ctx.storage_image_index.get(&img) else {
        return Ok(None);
    };
    if index >= 128
        || !crate::passes::resources::bindless_all_on()
        || !crate::passes::resources::address_table_usable(ctx)
    {
        return Ok(None);
    }
    let dims = ctx.image_dims.get(&img).copied().unwrap_or((Dim::Dim2D, false));
    let comp = ctx.image_comp.get(&img).copied().unwrap_or(crate::passes::ImageComp::Float);
    let level = coerce_image_coord32(ctx, lod, out, "air.write_texture level")?;
    let uint_ty = ctx.ty_uint();
    let level = match value_result_type(ctx, level)
        .or_else(|| out.iter().rev().find(|i| i.result_id == Some(level)).and_then(|i| i.result_type))
    {
        Some(ty) if ty == uint_ty => level,
        _ => {
            let cast = ctx.module.fresh_id();
            out.push(Instruction::new(Op::Bitcast, Some(uint_ty), Some(cast), vec![Operand::IdRef(level)]));
            cast
        }
    };
    let (table, word_ptr_ty, wide) = crate::passes::resources::ensure_address_table(ctx)?;
    let c0 = ctx.const_uint(0);
    let c1 = ctx.const_uint(1);
    let entry = ctx.const_uint(crate::passes::resources::TEXTURE_INDEX_BASE + index);
    let (lo, hi) = if let Some(u64_ty) = wide {
        let wptr = ctx.module.fresh_id();
        out.push(Instruction::new(
            Op::AccessChain,
            Some(word_ptr_ty),
            Some(wptr),
            vec![Operand::IdRef(table), Operand::IdRef(c0), Operand::IdRef(entry)],
        ));
        let word = ctx.module.fresh_id();
        out.push(Instruction::new(Op::Load, Some(u64_ty), Some(word), vec![Operand::IdRef(wptr)]));
        let lo = ctx.module.fresh_id();
        out.push(Instruction::new(Op::UConvert, Some(uint_ty), Some(lo), vec![Operand::IdRef(word)]));
        let c32 = ctx.const_uint(32);
        let shifted = ctx.module.fresh_id();
        out.push(Instruction::new(
            Op::ShiftRightLogical,
            Some(u64_ty),
            Some(shifted),
            vec![Operand::IdRef(word), Operand::IdRef(c32)],
        ));
        let hi = ctx.module.fresh_id();
        out.push(Instruction::new(Op::UConvert, Some(uint_ty), Some(hi), vec![Operand::IdRef(shifted)]));
        (lo, hi)
    } else {
        let mut half = |ctx: &mut Ctx, out: &mut Vec<Instruction>, which: Word| {
            let wptr = ctx.module.fresh_id();
            out.push(Instruction::new(
                Op::AccessChain,
                Some(word_ptr_ty),
                Some(wptr),
                vec![Operand::IdRef(table), Operand::IdRef(c0), Operand::IdRef(entry), Operand::IdRef(which)],
            ));
            let word = ctx.module.fresh_id();
            out.push(Instruction::new(Op::Load, Some(uint_ty), Some(word), vec![Operand::IdRef(wptr)]));
            word
        };
        let lo = half(ctx, out, c0);
        let hi = half(ctx, out, c1);
        (lo, hi)
    };
    let mask = ctx.const_uint(crate::reflect::BINDLESS_HEAP_SLOTS - 1);
    let bool_ty = ctx.ty_bool();
    let mut op2 = |ctx: &mut Ctx, out: &mut Vec<Instruction>, op: Op, ty: Word, a: Word, b: Word| {
        let r = ctx.module.fresh_id();
        out.push(Instruction::new(op, Some(ty), Some(r), vec![Operand::IdRef(a), Operand::IdRef(b)]));
        r
    };
    let first_slot = op2(ctx, out, Op::BitwiseAnd, uint_ty, lo, mask);
    let after = op2(ctx, out, Op::BitwiseAnd, uint_ty, hi, mask);
    let c24 = ctx.const_uint(24);
    let count = op2(ctx, out, Op::ShiftRightLogical, uint_ty, hi, c24);
    let above = op2(ctx, out, Op::ISub, uint_ty, level, c1);
    let held = op2(ctx, out, Op::ULessThan, bool_ty, above, count);
    let later = op2(ctx, out, Op::IAdd, uint_ty, after, above);
    let is_first = op2(ctx, out, Op::IEqual, bool_ty, level, c0);
    let later_or_none = ctx.module.fresh_id();
    out.push(Instruction::new(
        Op::Select,
        Some(uint_ty),
        Some(later_or_none),
        vec![Operand::IdRef(held), Operand::IdRef(later), Operand::IdRef(c0)],
    ));
    let slot = ctx.module.fresh_id();
    out.push(Instruction::new(
        Op::Select,
        Some(uint_ty),
        Some(slot),
        vec![Operand::IdRef(is_first), Operand::IdRef(first_slot), Operand::IdRef(later_or_none)],
    ));
    let heap = crate::passes::stage_input::bindless_storage_heap_var(ctx, image_ty, dims, comp);
    let ptr_ty = ctx.ty_ptr(StorageClass::UniformConstant, image_ty);
    let ptr = ctx.module.fresh_id();
    out.push(Instruction::new(
        Op::AccessChain,
        Some(ptr_ty),
        Some(ptr),
        vec![Operand::IdRef(heap), Operand::IdRef(slot)],
    ));
    let image = ctx.module.fresh_id();
    out.push(Instruction::new(Op::Load, Some(image_ty), Some(image), vec![Operand::IdRef(ptr)]));
    ctx.image_dims.insert(image, dims);
    ctx.image_comp.insert(image, comp);
    ctx.image_storage.insert(image);
    Ok(Some(image))
}

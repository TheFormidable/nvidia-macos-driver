; ModuleID = 'r_meshfc.metal'
source_filename = "r_meshfc.metal"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

%struct._mesh_t = type opaque

@_ZL10has_vcolor = internal unnamed_addr addrspace(2) global i8 undef, align 1
@_Z10has_vcolor.MTL_FC_INIT_0_b = linkonce_odr hidden local_unnamed_addr addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1
@_Z8use_clip.MTL_FC_INIT_1_b = linkonce_odr hidden local_unnamed_addr addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1
@_Z7layered.MTL_FC_INIT_2_b = linkonce_odr hidden local_unnamed_addr addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1
@__metal_implicit_fc_pred_0 = internal addrspace(2) global i8 0, align 1
@__metal_implicit_fc_pred_1 = internal addrspace(2) global i8 0, align 1
@__metal_implicit_fc_pred_2 = internal addrspace(2) global i8 0, align 1
@_ZL9no_vcolor = internal unnamed_addr addrspace(2) global i8 0, align 1
@__metal_implicit_fc_pred_3 = internal addrspace(2) global i8 0, align 1
@llvm.global_ctors = appending global [1 x { i32, void ()*, i8* }] [{ i32, void ()*, i8* } { i32 65535, void ()* @_GLOBAL__sub_I_r_meshfc.metal, i8* null }]
@llvm.compiler.used = appending global [4 x i8*] [i8* addrspacecast (i8 addrspace(2)* @__metal_implicit_fc_pred_0 to i8*), i8* addrspacecast (i8 addrspace(2)* @__metal_implicit_fc_pred_1 to i8*), i8* addrspacecast (i8 addrspace(2)* @__metal_implicit_fc_pred_2 to i8*), i8* addrspacecast (i8 addrspace(2)* @__metal_implicit_fc_pred_3 to i8*)], section "llvm.metadata"

; Function Attrs: mustprogress nounwind willreturn
define void @mf_mesh(%struct._mesh_t addrspace(7)* %0, i32 noundef %1, <3 x i32> noundef %2, <4 x float> addrspace(2)* nocapture noundef readonly "air-buffer-no-alias" %3, <4 x half> addrspace(2)* nocapture noundef readonly "air-buffer-no-alias" %4) local_unnamed_addr #0 {
  %6 = extractelement <3 x i32> %2, i64 0
  %7 = zext i32 %6 to i64
  %8 = getelementptr inbounds <4 x half>, <4 x half> addrspace(2)* %4, i64 %7
  %9 = load <4 x half>, <4 x half> addrspace(2)* %8, align 8, !tbaa !49, !alias.scope !52, !noalias !55
  %10 = icmp ult i32 %1, 4
  br i1 %10, label %11, label %34

11:                                               ; preds = %5
  %12 = getelementptr inbounds <4 x float>, <4 x float> addrspace(2)* %3, i64 %7
  %13 = load <4 x float>, <4 x float> addrspace(2)* %12, align 16, !tbaa !49, !alias.scope !55, !noalias !52
  %14 = and i32 %1, 1
  %15 = icmp eq i32 %14, 0
  %16 = extractelement <4 x float> %13, i64 2
  %17 = extractelement <4 x float> %13, i64 0
  %18 = select fast i1 %15, float %17, float %16
  %19 = and i32 %1, 2
  %20 = icmp eq i32 %19, 0
  %21 = extractelement <4 x float> %13, i64 3
  %22 = extractelement <4 x float> %13, i64 1
  %23 = select fast i1 %20, float %22, float %21
  %24 = insertelement <4 x float> <float poison, float poison, float 0.000000e+00, float 1.000000e+00>, float %18, i64 0
  %25 = insertelement <4 x float> %24, float %23, i64 1
  tail call void @air.set_position_mesh(%struct._mesh_t addrspace(7)* nocapture %0, i32 %1, <4 x float> %25) #5
  %26 = load i8, i8 addrspace(2)* @__metal_implicit_fc_pred_0, align 1
  %27 = icmp eq i8 %26, 0
  br i1 %27, label %29, label %28

28:                                               ; preds = %11
  tail call void @air.set_vertex_data_mesh.v4f16(%struct._mesh_t addrspace(7)* nocapture %0, i32 0, i32 %1, <4 x half> %9) #5
  br label %29

29:                                               ; preds = %28, %11
  %30 = load i8, i8 addrspace(2)* @__metal_implicit_fc_pred_1, align 1
  %31 = icmp eq i8 %30, 0
  br i1 %31, label %33, label %32

32:                                               ; preds = %29
  tail call void @air.set_clip_distance_mesh(%struct._mesh_t addrspace(7)* nocapture %0, i32 0, i32 %1, float -1.000000e+00) #5
  br label %33

33:                                               ; preds = %29, %32
  tail call void @air.set_vertex_data_mesh.f32(%struct._mesh_t addrspace(7)* nocapture %0, i32 1, i32 %1, float 5.000000e-01) #5
  br label %34

34:                                               ; preds = %33, %5
  %35 = icmp ult i32 %1, 2
  br i1 %35, label %36, label %55

36:                                               ; preds = %34
  %37 = mul nuw nsw i32 %1, 3
  %38 = icmp eq i32 %1, 0
  %39 = xor i1 %38, true
  %40 = zext i1 %39 to i8
  tail call void @air.set_index_mesh(%struct._mesh_t addrspace(7)* nocapture %0, i32 %37, i8 %40) #5
  %41 = add nuw nsw i32 %37, 1
  %42 = select i1 %38, i8 1, i8 3
  tail call void @air.set_index_mesh(%struct._mesh_t addrspace(7)* nocapture %0, i32 %41, i8 %42) #5
  %43 = add nuw nsw i32 %37, 2
  tail call void @air.set_index_mesh(%struct._mesh_t addrspace(7)* nocapture %0, i32 %43, i8 2) #5
  %44 = load i8, i8 addrspace(2)* @__metal_implicit_fc_pred_2, align 1
  %45 = icmp eq i8 %44, 0
  br i1 %45, label %51, label %46

46:                                               ; preds = %36
  %47 = load i8, i8 addrspace(2)* @_ZL9no_vcolor, align 1, !tbaa !57, !range !59
  %48 = icmp eq i8 %47, 0
  %49 = shufflevector <4 x half> %9, <4 x half> poison, <4 x i32> <i32 2, i32 1, i32 0, i32 3>
  %50 = select i1 %48, <4 x half> undef, <4 x half> %49
  tail call void @air.set_primitive_data_mesh.v4f16(%struct._mesh_t addrspace(7)* nocapture %0, i32 0, i32 %1, <4 x half> %50) #5
  br label %51

51:                                               ; preds = %46, %36
  %52 = load i8, i8 addrspace(2)* @__metal_implicit_fc_pred_3, align 1
  %53 = icmp eq i8 %52, 0
  br i1 %53, label %55, label %54

54:                                               ; preds = %51
  tail call void @air.set_render_target_array_index_mesh.i32(%struct._mesh_t addrspace(7)* nocapture %0, i32 %1, i32 1) #5
  br label %55

55:                                               ; preds = %54, %51, %34
  %56 = icmp eq i32 %1, 0
  br i1 %56, label %57, label %58

57:                                               ; preds = %55
  tail call void @air.set_primitive_count_mesh(%struct._mesh_t addrspace(7)* nocapture %0, i32 2) #5
  br label %58

58:                                               ; preds = %57, %55
  ret void
}

; Function Attrs: mustprogress nofree nosync nounwind readnone willreturn
declare i8 @air.normalize_function_constant_predicate.i8(i8) local_unnamed_addr #1

; Function Attrs: mustprogress nofree norecurse nosync nounwind readonly willreturn
define <4 x half> @mf_frag(<4 x float> %0, <4 x half> %1, float %2, <4 x half> %3, i32 %4) local_unnamed_addr #2 {
  %6 = load i8, i8 addrspace(2)* @_ZL10has_vcolor, align 1, !tbaa !57, !range !59
  %7 = icmp eq i8 %6, 0
  %8 = select fast i1 %7, <4 x half> %3, <4 x half> %1
  %9 = fptrunc float %2 to half
  %10 = insertelement <4 x half> %8, half %9, i64 3
  ret <4 x half> %10
}

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_position_mesh(%struct._mesh_t addrspace(7)* nocapture, i32, <4 x float>) local_unnamed_addr #3

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_vertex_data_mesh.v4f16(%struct._mesh_t addrspace(7)* nocapture, i32, i32, <4 x half>) local_unnamed_addr #3

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_clip_distance_mesh(%struct._mesh_t addrspace(7)* nocapture, i32, i32, float) local_unnamed_addr #3

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_vertex_data_mesh.f32(%struct._mesh_t addrspace(7)* nocapture, i32, i32, float) local_unnamed_addr #3

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_index_mesh(%struct._mesh_t addrspace(7)* nocapture, i32, i8) local_unnamed_addr #3

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_primitive_data_mesh.v4f16(%struct._mesh_t addrspace(7)* nocapture, i32, i32, <4 x half>) local_unnamed_addr #3

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_render_target_array_index_mesh.i32(%struct._mesh_t addrspace(7)* nocapture, i32, i32) local_unnamed_addr #3

; Function Attrs: argmemonly mustprogress nounwind willreturn
declare void @air.set_primitive_count_mesh(%struct._mesh_t addrspace(7)* nocapture, i32) local_unnamed_addr #3

; Function Attrs: mustprogress nofree nosync nounwind willreturn
define internal void @_GLOBAL__sub_I_r_meshfc.metal() #4 section "air.static_init" {
  %1 = load i8, i8 addrspace(2)* @_Z10has_vcolor.MTL_FC_INIT_0_b, align 1, !tbaa !57, !range !59
  store i8 %1, i8 addrspace(2)* @_ZL10has_vcolor, align 1, !tbaa !57
  %2 = load i8, i8 addrspace(2)* @_Z8use_clip.MTL_FC_INIT_1_b, align 1, !tbaa !57, !range !59
  %3 = load i8, i8 addrspace(2)* @_Z7layered.MTL_FC_INIT_2_b, align 1, !tbaa !57, !range !59
  %4 = xor i8 %1, 1
  store i8 %4, i8 addrspace(2)* @_ZL9no_vcolor, align 1, !tbaa !57
  %5 = tail call i8 @air.normalize_function_constant_predicate.i8(i8 %1) #6
  store i8 %5, i8 addrspace(2)* @__metal_implicit_fc_pred_0, align 1
  %6 = tail call i8 @air.normalize_function_constant_predicate.i8(i8 %2) #6
  store i8 %6, i8 addrspace(2)* @__metal_implicit_fc_pred_1, align 1
  %7 = tail call i8 @air.normalize_function_constant_predicate.i8(i8 %4) #6
  store i8 %7, i8 addrspace(2)* @__metal_implicit_fc_pred_2, align 1
  %8 = tail call i8 @air.normalize_function_constant_predicate.i8(i8 %3) #6
  store i8 %8, i8 addrspace(2)* @__metal_implicit_fc_pred_3, align 1
  ret void
}

attributes #0 = { mustprogress nounwind willreturn "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="128" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #1 = { mustprogress nofree nosync nounwind readnone willreturn }
attributes #2 = { mustprogress nofree norecurse nosync nounwind readonly willreturn "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="128" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #3 = { argmemonly mustprogress nounwind willreturn }
attributes #4 = { mustprogress nofree nosync nounwind willreturn "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="0" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #5 = { argmemonly nounwind willreturn }
attributes #6 = { nounwind readnone willreturn }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7, !8}
!air.mesh = !{!9}
!air.fragment = !{!30}
!air.compile_options = !{!39, !40, !41}
!air.function_constants = !{!42, !43, !44}
!llvm.ident = !{!45}
!air.version = !{!46}
!air.language_version = !{!47}
!air.source_file_name = !{!48}

!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 26, i32 5]}
!1 = !{i32 1, !"wchar_size", i32 4}
!2 = !{i32 7, !"frame-pointer", i32 2}
!3 = !{i32 7, !"air.max_device_buffers", i32 31}
!4 = !{i32 7, !"air.max_constant_buffers", i32 31}
!5 = !{i32 7, !"air.max_threadgroup_buffers", i32 31}
!6 = !{i32 7, !"air.max_textures", i32 128}
!7 = !{i32 7, !"air.max_read_write_textures", i32 8}
!8 = !{i32 7, !"air.max_samplers", i32 16}
!9 = !{void (%struct._mesh_t addrspace(7)*, i32, <3 x i32>, <4 x float> addrspace(2)*, <4 x half> addrspace(2)*)* @mf_mesh, !10, !11}
!10 = !{}
!11 = !{!12, !26, !27, !28, !29}
!12 = !{i32 0, !"air.mesh", !13, !"air.arg_type_name", !"mesh<FV, FP, 4, 2, triangle>", !"air.arg_name", !"m"}
!13 = !{!"air.mesh_type_info", !14, !21, i32 4, i32 2, !"air.triangle"}
!14 = !{!15, !16, !18, !20}
!15 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!16 = !{!"air.function_constant", !17, !"air.mesh_vertex_data", i32 0, !"generated(6vcolorDv4_Dh)", !"air.arg_type_name", !"half4", !"air.arg_name", !"vcolor"}
!17 = !{i8 addrspace(2)* @__metal_implicit_fc_pred_0, !"bool", !"has_vcolor"}
!18 = !{!"air.function_constant", !19, !"air.clip_distance", !"air.arg_type_name", !"float", !"air.arg_name", !"clip"}
!19 = !{i8 addrspace(2)* @__metal_implicit_fc_pred_1, !"bool", !"use_clip"}
!20 = !{!"air.mesh_vertex_data", i32 1, !"generated(5alphaf)", !"air.arg_type_name", !"float", !"air.arg_name", !"alpha"}
!21 = !{!22, !24}
!22 = !{!"air.function_constant", !23, !"air.mesh_primitive_data", i32 0, !"generated(6pcolorDv4_Dh)", !"air.arg_type_name", !"half4", !"air.arg_name", !"pcolor"}
!23 = !{i8 addrspace(2)* @__metal_implicit_fc_pred_2, !"bool", !"no_vcolor"}
!24 = !{!"air.function_constant", !25, !"air.render_target_array_index", !"air.arg_type_name", !"uint", !"air.arg_name", !"layer"}
!25 = !{i8 addrspace(2)* @__metal_implicit_fc_pred_3, !"bool", !"layered"}
!26 = !{i32 1, !"air.thread_index_in_threadgroup", !"air.arg_type_name", !"uint", !"air.arg_name", !"tid"}
!27 = !{i32 2, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint3", !"air.arg_name", !"tg"}
!28 = !{i32 3, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"quads"}
!29 = !{i32 4, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 8, !"air.arg_type_align_size", i32 8, !"air.arg_type_name", !"half4", !"air.arg_name", !"colors"}
!30 = !{<4 x half> (<4 x float>, <4 x half>, float, <4 x half>, i32)* @mf_frag, !31, !33}
!31 = !{!32}
!32 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"half4"}
!33 = !{!34, !35, !36, !37, !38}
!34 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos", !"air.arg_unused"}
!35 = !{i32 1, !"air.function_constant", !17, !"air.fragment_input", !"generated(6vcolorDv4_Dh)", !"air.center", !"air.perspective", !"air.arg_type_name", !"half4", !"air.arg_name", !"vcolor"}
!36 = !{i32 2, !"air.fragment_input", !"generated(5alphaf)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float", !"air.arg_name", !"alpha"}
!37 = !{i32 3, !"air.function_constant", !23, !"air.fragment_input", !"generated(6pcolorDv4_Dh)", !"air.center", !"air.perspective", !"air.arg_type_name", !"half4", !"air.arg_name", !"pcolor"}
!38 = !{i32 4, !"air.function_constant", !25, !"air.render_target_array_index", !"air.arg_type_name", !"uint", !"air.arg_name", !"layer", !"air.arg_unused"}
!39 = !{!"air.compile.denorms_disable"}
!40 = !{!"air.compile.fast_math_enable"}
!41 = !{!"air.compile.framebuffer_fetch_enable"}
!42 = !{i8 addrspace(2)* @_Z10has_vcolor.MTL_FC_INIT_0_b, !"bool", !"has_vcolor", i32 0}
!43 = !{i8 addrspace(2)* @_Z8use_clip.MTL_FC_INIT_1_b, !"bool", !"use_clip", i32 1}
!44 = !{i8 addrspace(2)* @_Z7layered.MTL_FC_INIT_2_b, !"bool", !"layered", i32 2}
!45 = !{!"Apple metal version 32023.883 (metalfe-32023.883)"}
!46 = !{i32 2, i32 8, i32 0}
!47 = !{!"Metal", i32 4, i32 0, i32 0}
!48 = !{!"r_meshfc.metal"}
!49 = !{!50, !50, i64 0}
!50 = !{!"omnipotent char", !51, i64 0}
!51 = !{!"Simple C++ TBAA"}
!52 = !{!53}
!53 = distinct !{!53, !54, !"air-alias-scope-arg(4)"}
!54 = distinct !{!54, !"air-alias-scopes(mf_mesh)"}
!55 = !{!56}
!56 = distinct !{!56, !54, !"air-alias-scope-arg(3)"}
!57 = !{!58, !58, i64 0}
!58 = !{!"bool", !50, i64 0}
!59 = !{i8 0, i8 2}

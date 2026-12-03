use super::*;

// Dedicated loop exits (what LLVM's LoopSimplify guarantees): every block a loop exits to is entered only from inside
// that loop. A loop that leaves through two edges to a block that is also reached from outside the loop (a `for`
// with an early `break` whose exit is the merge of an enclosing `if`, as in MetalTest's bulb()) has no structured
// form, and the planner used to give it to the construct-tree dispatcher: a state machine of OpSwitch over a
// selector, which NVIDIA's compiler turns into jump tables (BRX) and a local-memory stack. Splitting the exit gives
// the loop a merge of its own, so the ordinary structured plan admits it.
//
// For an exit E of loop L with a predecessor outside L, a block X = %metal2vulkan.dexit.N is put between L and E:
// every edge from L to E goes to X instead, X branches to E, and each phi of E takes the values that came from L
// through a phi in X. Only branches and phis change; no instruction is moved or duplicated.

pub(in crate::native) const DEDICATED_EXIT_PREFIX: &str = "%metal2vulkan.dexit.";

fn predecessors(blocks: &[BodyBlock]) -> HashMap<String, Vec<String>> {
    let mut preds: HashMap<String, Vec<String>> = HashMap::default();
    for block in blocks {
        for succ in block_successors(block) {
            let entry = preds.entry(succ).or_default();
            if !entry.contains(&block.name) {
                entry.push(block.name.clone());
            }
        }
    }
    preds
}

/// The blocks with every loop exit dedicated, or None when nothing needed it (or a block has no typed carrier).
pub(in crate::native) fn dedicate_loop_exits(blocks: &[BodyBlock]) -> Option<Vec<BodyBlock>> {
    if blocks.iter().any(|block| block.typed.is_none()) {
        return None;
    }
    let mut out = blocks.to_vec();
    let mut counter = 0usize;
    let mut changed = false;
    // a split can make a new exit for an enclosing loop; a few rounds always settle (each split strictly reduces
    // the number of exit blocks shared with the outside)
    for _round in 0..8 {
        let forest = loopforest::analyze(&out);
        let preds = predecessors(&out);
        let mut split_one = false;
        'loops: for lp in &forest.loops {
            let body: HashSet<&str> = lp.body.iter().map(String::as_str).collect();
            let mut exits: Vec<String> = Vec::new();
            for name in &lp.body {
                let Some(block) = out.iter().find(|b| &b.name == name) else {
                    continue;
                };
                for succ in block_successors(block) {
                    if !body.contains(succ.as_str()) && !exits.contains(&succ) {
                        exits.push(succ);
                    }
                }
            }
            for exit in exits {
                let exit_preds = preds.get(&exit).cloned().unwrap_or_default();
                let (inside, outside): (Vec<String>, Vec<String>) =
                    exit_preds.into_iter().partition(|p| body.contains(p.as_str()));
                if outside.is_empty() || inside.is_empty() {
                    continue;
                }
                let x = format!("{DEDICATED_EXIT_PREFIX}{counter}");
                counter += 1;
                // X: one phi per phi of E, over the inside predecessors; then `br E`
                let mut carrier = crate::native::tir::lower_block_carrier(
                    &x,
                    &[format!("br label {exit}")],
                    &crate::fxhash::HashMap::default(),
                )?;
                let exit_block = out.iter_mut().find(|b| b.name == exit)?;
                let exit_typed = exit_block.typed_mut()?;
                let mut forwarded: Vec<(String, crate::native::ir::LlType, Vec<(crate::native::ir::LlValue, String)>)> = Vec::new();
                for inst in &exit_typed.insts {
                    if inst.opcode != "phi" {
                        continue;
                    }
                    let Some((ty, incoming)) = inst.phi_incoming().as_ref() else {
                        return None;  // an unparsed phi: leave the function to the other planners
                    };
                    let result = inst.result.clone()?;
                    let from_inside: Vec<(crate::native::ir::LlValue, String)> =
                        incoming.iter().filter(|(_, p)| inside.contains(p)).cloned().collect();
                    forwarded.push((result, ty.clone(), from_inside));
                }
                for (k, (result, ty, from_inside)) in forwarded.iter().enumerate() {
                    let name = format!("{x}.v{k}");
                    carrier.push_value_phi(&name, ty, from_inside);
                    let mut incoming: Vec<(crate::native::ir::LlValue, String)> = exit_typed
                        .insts
                        .iter()
                        .find(|i| i.opcode == "phi" && i.result.as_deref() == Some(result.as_str()))
                        .and_then(|i| i.phi_incoming().as_ref().map(|(_, inc)| inc.clone()))?
                        .into_iter()
                        .filter(|(_, p)| !inside.contains(p))
                        .collect();
                    incoming.push((crate::native::ir::LlValue::Local(name), x.clone()));
                    exit_typed.set_phi_incomings(result, &incoming);
                }
                for pred in &inside {
                    let block = out.iter_mut().find(|b| &b.name == pred)?;
                    block.typed_mut()?.redirect_successor(&exit, &x);
                }
                // X goes right before E, so the block order stays a valid emission order
                let at = out.iter().position(|b| b.name == exit)?;
                out.insert(
                    at,
                    BodyBlock {
                        name: x.clone(),
                        role: BlockRole::Normal,
                        typed: Some(carrier.into()),
                    },
                );
                split_one = true;
                changed = true;
                break 'loops;
            }
        }
        if !split_one {
            break;
        }
    }
    changed.then_some(out)
}

# Demon's Souls: #817 device evidence and mixed SRT repair
Capture 20261201-152303, same driver binary. Last seven heavy windows:
#815 152 flips/35.312 s, #817 155/35.364 s (4.304 vs 4.383 flips/s).
Download 51.906 -> 53.073 ms/flip; PM4 thread CPU 161.59 -> 161.33 ms/flip.
No native snapshot in sampled packets. Mixed reports: 13 refusals at exactly 16
words without reader refusal for VS 1114dd977f3d0adb (21 eligible leaves) and
aff9c7ef505c6253 (18). PS d9a54cb7b549b1b9 refused before any deferred word.
The 24-block dbdf1d552109bd9d plan has 11 conditions, not <=8. Exhaustive
ternary replay found only blocks 5,13,15 invariant, identical to old frontier
proof. Remove extra proof on the hot path rather than increase the budget.
First guest ISA branch compares s2 with a count loaded from a GPU-written buffer;
do not fake the count. Writer candidates 1cb7de463e98c8d1 (8 observations,
2 ambiguous) for dbdf and 22e0328668b00aa3 (24 observations for the three
scalar consumers, all nonambiguous). Only the latter producer ISA was exported
in #817; its formatted load/store repeats source elements with a modulo index.
No CPU producer substitution is justified without actual descriptors and data.
Repair: 32-word shared budget; validate unique flat destinations, group by
native buffer and merge adjacent ranges with identical source/destination
stride. One initial barrier, update/copy WAW barrier, one final barrier; no
GPU->CPU wait. Pure trial, ownership checks and deferred lifetime unchanged.
Success and failure logs have separate budgets; first refused address recorded.
Capture known producers at first use and log their already consumed inputs
without new reads or waits. Producer claims are not proof of executed stores.
Local host test: 128000 differential copy layouts, 2112000 words, ASan/UBSan;
this tests grouping, not Vulkan, device coverage or FPS. No gameplay gain claimed.

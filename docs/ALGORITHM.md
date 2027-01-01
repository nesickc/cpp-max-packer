# Packing algorithm: current design

This is the current search design. Unlike the [spec](../doc/spectrapack-spec.md),
everything here is **tunable**: change weights, page sizes, catalogs, schedules and
recovery behaviour freely when `python tools/scoreboard.py` shows an improvement and
the validity rules in spec §5.3 and §6 still hold. Update this file with the change;
no decision record is needed. This file began with spec v0.2 §6 and is updated
through 2027-01-01. Historical rationale lives in
`spec/decisions/` and `doc/T-*.md` (frozen).

## Desktop 45-degree orientations

The desktop offers the `cube45` preset through **Include 45° turns**: the original 24 ordered cube orientations,
followed by `R_x45 * R_cube`, `R_y45 * R_cube`, and `R_z45 * R_cube` in that order.
These 96 unique proper rotations include positive and negative diagonal turns
around all three world axes. They do not sample every combination of Euler angles.
The native resolver records normalized, sign-canonical quaternions through the
existing custom catalog contract. Its version-1 SHA256 is
`7434d4e2eb8cd12e6a67af3a5d636a7435a4e50da043777586ff0fbff9eae4ef`.
Cardinal orientations stay first; more orientations share the existing time and
memory budgets, so a larger catalog does not guarantee a higher count in every
bounded run. The 24-orientation cube mode remains the desktop default. All
placements still require full-resolution validation.

## Baseline

For a box, generate a grid of oriented object AABBs for each allowed baseline orientation. For dimensions `b_x,b_y,b_z`, pair gap `c_p`, and wall gap `c_w`, the candidate count along axis `j` is:

`n_j = max(0, floor((L_j - 2*c_w + c_p) / (b_j + c_p)))`

Place the grid deterministically and validate it using authoritative geometry. Preserve its best result as a starting incumbent. Account conservatively for numerical uncertainty in the floor and check boundary placements. This baseline deliberately works in physical coordinates, so a coarse voxel grid cannot prevent an obvious exact box tiling.

At zero pair clearance, where an axis has slack, the grid spreads it as equal margins between
copies and walls without changing the count. Flush bounds can overlap by rounding, which
sends every pair to the full mesh checks: on an enveloped part that measured about a
thousand times the work and consumed the baseline's whole allowance on the plain grid. An exact fit has no slack and stays flush. Wall
containment is proved from a copy's bounds at zero wall clearance as well, so a copy's mesh
is expanded only when another check needs it.

A staggered-row seed from T015-P1 used to follow the grid. Later phases always superseded it in timed runs, so it was
removed on 2026-11-16 with its `diagnostics.stagger` record.

Zero-clearance validation uses the same authoritative bounds as positive clearance.
For cardinal poses, exact dyadic comparisons keep source extrema and translations
separate: a nonnegative axis gap excludes positive interior overlap, including
exact contact. The oblique support certificate still requires a strictly positive
enclosed projected gap, even when the requested clearance is zero. Inconclusive
bounds retain full solid validation; no tolerance is subtracted from clearance.
Fresh result loading rebuilds these proofs from authoritative geometry and poses.
STL export applies the same exact bounds proof to the independently imported
quantized vertices, so original-model bounds cannot authorize a staged mesh.

This raises the zero-clearance Pryanik-2 result from 1 to 360 valid copies at both
2 and 4 mm manual pitch under the 60-second settings of the time. The grid
produced 330 and the since-removed staggered seed 360; no saved
item-specific poses are used. That validation fix alone left the positive-clearance
result at 340.

Timed runs extend the physical grid search with residual block layouts. For each
allowed orientation, fill a rectangular region with a uniform grid, then consider
all six orders of cutting its unused space into three disjoint slabs. Recursively
fill those slabs with permitted orientations. Search depths 1–3 in order; memoize
region dimensions/depth with a bounded cache (at most 32,768 nodes, also limited by
available scratch). Only complete proposals exceeding the retained count enter
full native validation. This rearranges the layout without changing manual pitch.
Positive pair/wall distances receive a small additional proposal margin, never a
reduction; zero pair clearance remains zero.

The unchanged 60-second benchmark improves the positive-clearance Pryanik result
from 340 to 343 at both 2 and 4 mm manual pitch. Both saved layouts pass fresh
native validation. The zero-clearance floor remains 360; the 388-copy bounding-box
reference is still only a reference, not a native-validated solver result.
Later phases now supersede that, but residual blocks are still the only phase
that reaches 74 Yasya copies (70 to 72 without them).

Timed runs then search interlocking rows using the accepted mesh. For each of up
to 24 permitted orientations, choose the shortest AABB axis for layers and the
longest for columns. Clip mesh triangles into 64 x 32 row/height bins and retain
their column intervals. These envelopes preserve sloping edges and thin wings
better than whole-triangle bounding boxes, but fill cavities and are only search
screens. They never establish validity.

First search height-staggered rows: sweep box-fitting pitches, four lateral row
offsets, signed column rises derived from object height, and 32 vertical phases.
Wrap each column's height into a periodic stack and count its individual layers.
Screen neighboring columns, rows and layers against the requested Euclidean pair
gap. Extra proposal spacing is not an additional required clearance in the screen.
If no improving height proposal survives, try coplanar rows with 16 lateral
phases, fractional pitches and alternating/progressive offsets as before.
Work is bounded at 32 million units per orientation, with half the remaining work
reserved for the coplanar fallback (a bound on one envelope search, not on the phase). Shared cancellation, deadline and memory
admission remain enforced. Only the highest improving proposal from each
orientation enters native validation; invalid or indeterminate results cannot
replace the incumbent. With zero wall clearance, all interlocking planners keep the
same tiny inward margin as mixed layouts whenever an axis has room for it, so
rounding cannot push the far-wall column outside the box; an exact single fit is
unchanged.
The search uses no asset names, saved poses or altered physical constraints, and
does not change manual voxel pitch. Mixed rows (below) now
reach every count these rows reached in the scoreboard and practical cases; each
of the two single-orientation planners is kept because it alone packs its own
test fixture (wings across layers; diamonds in one fixed rotation).

After retaining those uniform layouts, timed search tries mixed orientations.
Pairs come from the permitted catalog and differ by a half-turn around a world
axis. Prioritize the retained layout's orientation, then test two-state patterns
alternating columns, rows, layers, or their checkerboards. Align each rotated
AABB minimum independently. First try paired layers with sideways offsets of
1/8, 3/16 and 1/4 of the oriented row extent and signed height shifts from -7/16
through -1/16 of the layer extent; then retain the existing single-axis sweeps.
These are relative translations, not rescaling of geometry or the FFT pitch.
Pitches come from the box spans, reserving space for both the sideways shift and
any positive height shift before spacing the layers. Full-span height spacing
remains an alternative because compression can obstruct interlocking neighbors.
Stretching unshifted layers to both walls can discard shifted copies in the last
layer. Every stack is counted within its actual wall limits. Finite layer pairs and rows do
not need to accommodate imaginary neighbors outside the proposed layout. A tiny
scale-aware inward proposal margin avoids rounding a zero-wall seed outside the box.
Reject impossible vertical stacks and column chains before sweeping row spacing
and offsets; these independent screens avoid repeating the expensive mesh checks.
The two envelopes share the remaining work/vertex allowance, with a 64-million
work cap each for mixed proposals and 32 million for single-orientation proposals.
Neighbor screens cover both orientations and nearby layers. Only
an improving complete layout that passes the independent native validator replaces
the incumbent. Fixed/catalog rotation permissions remain unchanged.

Deep interlocking also needs an efficient independent native proof. Validator v5
can partition the authoritative solid into 64 closed slabs along its shortest
local axis. Every intersecting triangle contributes its complete in-plane
supports, so the slabs enclose material, including filled cavities. For compatible
cardinal poses, every occupied slab pair must prove the requested distance using
orthogonal slab-axis and normalized in-plane lower bounds. Directed interval
arithmetic encloses the original doubles; zero clearance still requires a real
separating gap in this certificate. Unsupported or inconclusive pairs use the
existing full classifier. Arithmetic/resource/control failures stay indeterminate.
Tables belong to one validation call and are rebuilt during fresh result loading.

Validator v6 adds interval shell witnesses. When world-coordinate addition is
inexact, shell witnesses retain their outward
intervals. Inverse-transform the entire interval into the target's local frame,
prove it misses every boundary triangle, then classify its midpoint with exact
ray predicates. This resolves separated solids without treating rounded vertices
as exact or relaxing overlap/clearance rules. Strict segment/triangle AABB rejection
skips irrelevant ray predicates; all broad-phase and exact work share one budget.
Boundary and clearance checks cache the second mesh's outward triangle bounds
per pair and reuse each first-triangle row bound. A downward-rounded gap on any
axis can prove strict Euclidean clearance; unresolved pairs retain the exact
distance checks. A budgeted spatial partition groups up to 32 triangles under
outward union bounds, allowing separated groups to be skipped. Unresolved leaves
retain the same exact predicates with their original face indices. Checked scratch
admission, cancellation and allocation failure remain fail-closed. This avoids
recomputing the same bounds millions of times during fresh result validation.

For inexactly represented transformed vertices, overlapping triangle bounds alone
cannot establish contact. Validator v7 tries face normals and edge-derived axes,
then projects outward vertex intervals onto each finite axis. A strict projection
gap certifies disjoint boundaries; unresolved leaves remain indeterminate. Shell
witness and requested-clearance checks still follow. Rounded vertices suggest
axes only and never supply the proof.

Validator v8 proves a positive pair clearance for poses that are not cardinal.
Exact triangle distances need cardinal poses, so until v7 any other pair passed
only when its bounding boxes were already clear by the clearance: a copy in a
45-degree turn could not be validated beside another one, however far apart
their surfaces were. Now every triangle pair that outward bounds do not put
farther apart than the clearance is projected onto the rounded direction between
its two closest points. Along any axis a triangle projects between its
vertices, so a gap between the two projected ranges, divided by the axis
length, is a lower bound of the distance. The ranges come from the vertex
intervals that enclose the actual rigid transforms, the gap is rounded down and
the threshold up, and the gap must be strictly above the clearance. One
unproved triangle pair leaves the copy pair indeterminate, so a pair at exactly
the clearance or nearer is never accepted; unlike the exact path, this one
cannot call a pair invalid. Cardinal pairs keep the exact path unchanged.

The positive-clearance benchmark now finds 435 validated Pryanik-2 copies, up
from 425 with mixed orientations, without changing the box, 1/1 mm clearances, permitted rotations or
60-second budget. The bounded search can still miss layouts; these counts are
best found, not optimality claims.

## Whole-arrangement compaction

After physical seeding, timed box searches compact the retained arrangement along
each world axis, starting with Z to match the occupied-height objective. Four sweeps alternate
directions so that space opened along one axis can be reused on a later sweep.
Existing copies retain their rotations. Search-only triangle interval envelopes
use 64 x 64 transverse bins relative to each oriented object's size; translations
stop at proposed mesh contacts, with a small positive numerical cushion.

Before each axis slide, bounded whole-layout trials contract the distances
between copy bounds by up to ten percent. Only translations change; each solid's
dimensions and catalog rotation stay fixed. Eight bisection trials retain only
native-valid improvements. This can recover diagonal slack even when the coarse
column envelopes overlap at the valid starting positions. The bunny's 47 and the
bracket's 62 copies came from layouts contracted this way (46 and 60 without).

Mixed-orientation seeding also tries a relative headroom proposal when ordinary
screening finds no improvement. It adds one sixteenth of oriented object height
to the proposal range, then maps copy positions back into the actual box before
validation. The validation context, physical container, geometry and clearances
never change. This fallback addresses false rejection by filled transverse bins;
it is not evidence that a proposal fits until native validation accepts it. It is
what reaches 27 Bulba copies in 410 x 350 x 285 mm in 90 s (24 without it).

After each axis, try refilling at retained transverse positions, wall alignments,
and quarter/half-extent offsets. New copies use permitted catalog orientations
with the retained AABB extents. Drops can search disconnected free intervals;
this is final-placement packing, not a collision-free insertion-path simulation.
No asset names, saved layouts, geometry scaling or model-specific distances enter
this search. The second copy of both positive-clearance L-prism cases comes from
this refill (one copy without it).

Every changed arrangement and every insertion passes native validation.
Compaction, refill and the growing AABB grid validate incrementally against the
last accepted solution: a copy whose ID and pose match the base copy at the same
index keeps that solution's containment and mutual pair results, and every other
copy is checked against the container and all copies. Input and orientation checks
still cover every copy, and saved results are always freshly validated in full.
Failed trials roll back to the last validated working arrangement. Equal-count
improvements use the existing enclosing-Z-span, then XY-span-sum ranking, so
compaction is visible even when another copy does not fit. The memory cap, the
deadline and Stop bound the pass. Interval filling remains
conservative and axis-wise motion can stop in a local minimum; this is not a
claim that all remaining gaps are removable.

After the sweeps, gap filling inserts single copies in any permitted rotation.
It draws the walls and every placed copy (grown by the pair clearance) into one
grid of the box: the cells a copy's surface may reach, by an exact triangle/cell
test with the cells a millionth larger, and the cells that surface encloses, by
flooding the outside. Each rotation of the part is drawn the same way, with its
low corner just inside a cell so that it can sit against a wall, and kept as a
list of cells, surface first, in a fixed scattered order. A translation is free
when none of those cells is blocked; a blocked one is usually given up after a
few cells. Every rotation walks its translations from the bottom up (Z, then Y,
then X) to its first free one, on all threads, and the lowest across rotations is
proposed and validated incrementally. A rejection moves that rotation on by one
translation; an accepted copy is drawn into the grid and every rotation looks at
its translation again. Rotations that give the same cells are scanned once.

The grid's pitch is the run's pitch, or about 40^3 cells across the part's bounds
if that is coarser, and no coarser than a quarter of the part's thickness (twice
its volume over its surface area, the thickness of a plate). Bounds alone are a
poor guide for a thin part: a 4 mm ribbed plate that fills 3 % of its bounds got
2.4 mm cells, which roughly double the plate, and copies that fit between its
lattice layers were never proposed. The pitch coarsens while the grids would
exceed the memory allowance or the walk would have more than 2^27 translations.
A test per translation is what makes the fine grid affordable: one FFT correlation
of that box at 1 mm would pad to about 60 million cells per rotation.
Cells are conservative proposals: the native validator decides every insertion.

The exact-contact L-prism case stays at one copy: its unresolved contact verdicts
are not bypassed by compaction.

Slides take at most half of the phase's time, also inside a whole-layout
validation; gap filling and inserting copies (next section) take the rest.
Before, slides on a dense layout could use the whole budget: 660 spheres spent
30 s in them without a change. They also end after 1.3 billion units of validator
work (`kSlideValidationWork`): whole-layout
trials on a heavy envelope take seconds each, and with only the time share the
46th benchy came about 7 s later (the slides did 3.8 billion units in their half).
A slide check cut short by that bound ends the slides only; the phase goes on.

Gap filling, repacking and one-more-copy insertion (next two sections) take turns:
each can leave room for the others. When none adds a copy and time remains, the
fill asks for a grid half again as fine, up to three times, and stops when the
pitch can no longer get finer. The ribbed plate (a local model, 400 x 240 x 200 mm
box, 60 s) went from 69 to 83 copies as its envelope and from 67 to 87 as the
exact mesh; the 64 of its lattice are unchanged.

A result is published after one fresh validation of the whole layout, while an
added copy is checked against the rest only. Saving has 30 s for that validation,
so the phase keeps a copy only while the whole check takes at most 10 s
(`kWholeCheckTime`) on this machine. Checks of added copies repeat the setup a whole
check does once, so the sum of their times is too high; when it reaches the bound
the whole check is run and its time used. When that fails, filling and insertion end
as a resource limit with the last layout that fits, and repacking looks for another
arrangement. Until 1 January 2027 the bound was 1.3 billion units of validator work,
reached after 2.5 s on the exact ribbed plate and 5.4 s on pryanik_2, and it turned
down layouts of 88 to 90 exact plates. A validation now has no work bound of its own:
the caller's deadline and Stop end it.

## Repacking

The phases above only add copies or move them a little, so an early placement that
blocks a better arrangement stays. Repacking undoes such choices. A trial takes out
the one to eight copies nearest to a random point of the box and fills the hole
again greedily, in rotations of which a random third is left out, from a random
corner of the box with a random slowest axis. It keeps the result when it holds at
least as many copies. Keeping equal counts matters: the layout drifts through
arrangements of the same count until one has room for another copy.

Trials use gap filling's cells, pitch and translation test. Each thread has its own
grid that counts how many copies reach a cell, so a copy can be taken out as well as
put in, and only translations that touch the hole are tried. A kept trial goes into a
layout that the threads share; a thread whose trial started from an older layout
checks that its hole and its new places are still as they were. Nothing is validated
until the shared layout has more copies than the last accepted one. Then the validator
checks the whole proposal, and a rejection returns the threads to the accepted layout.

Repacking gives up after a quarter of the time left without a gain (half, once it has
gained a copy), or after 200 trials per copy. The second bound is for small layouts:
ten tiles run through 1,800 trials in 30 ms and need the time for insertion. Holes of
up to 8 copies reached 95 to 97 enveloped plates, holes of up to 16 reached 88 to 91.

In 60 s the ribbed plate goes from 83 to 95-99 copies as its envelope (the count varies
between runs) and from 87 to 96 as the exact mesh. Dense lattices and compact parts gain
nothing: 660 spheres see no better arrangement, and ulamok (36) keeps its count.

## One more copy

When neither finds a free place, a copy may still fit where its neighbours
can move aside. This search keeps two pictures of the part, neither of which
proves anything: a signed distance field (negative inside) on about 400,000
nodes, reaching past the bounds by the pair clearance, and up to 4,000 points on
the surface. Field nodes within two cells of a triangle hold the exact distance
to it, the rest the distance to the triangle nearest to a neighbouring node;
signs come from the parity of surface crossings along X. Two copies overlap
where a surface point of one lies nearer to the other than the pair clearance
plus a margin. Its depth, and the field's gradient there, say how far and which
way the two should part. Both copies' points are read against the other's field.

A new copy starts as a seed, a tenth of full size, on a grid of points through
the box (half a part apart, the emptiest first), in every rotation that gives a
different solid and fits the box. It grows by 2 % of full size per round for as
long as the deepest overlap stays shallow. Each round every pushed copy takes
half of the translation that best answers its points in the least-squares sense
(a 3 x 3 system, so pushes that a wall blocks or that cancel do not dilute the
rest); its neighbour takes the other half. Walls are exact for a box and simply
limit the move. Only copies that have moved are looked at, with whatever they
come near, and an attempt that moves more than 64 copies is given up: one copy
is made room for nearby. Every eighth point carries the growth and all of them
finish the layout. When the overlap stops shrinking for 60 rounds the layout is
jammed and the next seed is tried. Attempts do not depend on each other and run
on all threads. When one settles the others give way, so its layout reaches the
validator at once instead of after attempts that can take seconds each; if it is
rejected, the attempts cut short are tried again first. Each copy the validator
accepts is published at once, since insertion takes the rest of the time.

Growing in matters. A full-size copy dropped into a dense spot overlaps deeply,
and the nearest way out of a neighbour is often the wrong one: with five tiles
in a square, one start in 262 settled. The seed is a search device only; every
layout offered to the validator holds the full-size copy.

A copy that has moved is validated anew against all its neighbours, so it keeps
the full gap and margin to each of them, also to one it sat nearer to before;
letting such pairs stay as close as they were produced layouts that touched.
The margin starts at half a field step and halves, up to three times, when the
layout jams with it. A settled layout is validated incrementally, the moved
copies and the new one against everything; a rejection ends the attempt.

In 60 s the bunny (packing envelope, 400 x 340 x 285 mm, zero clearance) goes
from 45 copies to 47, and five tiles fit a 27.4 mm square at zero pair clearance
with the fifth turned 45 degrees (4 before). Other cases keep their counts.
Dense lattices have no slack to gather and give every seed up within
milliseconds. On the exact Pryanik-2 mesh a 436-copy layout settled once, but
its validation did not finish in the time left. Until validator v8 a copy in a
45-degree turn could not be validated beside another at a positive pair
clearance, so the five-tile layout was proposed and rejected at 0.1 mm; with v8
that case goes from 4 to 5 as well. Rotations of placed copies never change,
and a copy never moves to a different gap.

## Layered double lattices

Flat parts often pack densest as identical layers in which a copy and its twin,
turned half a turn about an axis in the layer, alternate so that thin rims and
tabs nest over and under each other. Right after the seeded phase, timed box
searches look for such layouts. For every world axis `k` and every pair of cube
rotations with the same extent along `k` (unordered, one per class of the half
turns that preserve the box), the copies share slabs of that thickness. In the
slab plane rotation A sits on a lattice `i(px, 0) + j(sx, py)` and rotation B on
the same lattice offset by `s`; slabs repeat along `k`, spread evenly over the
height and at least the pair clearance apart. Flipped twins are searched first,
then single rotations, then the rest.

The part is rasterized once per bounds corner in its own frame (on the run's
raster threads), with the lattice anchored at that corner; with a positive pair
clearance the placed copy is also grown by it plus a micrometre-scale gap. A
cube rotation only permutes and reverses cell axes, so every rotation's field
anchored at its posed low corner comes from at most eight rasters without
resampling. One FFT correlation per rotation pair, read at zero offset along `k`,
gives the plan offsets at which the two copies would meet (the no-fit map). The
lattice search then only reads maps: periods must avoid the A-A and B-B maps, and
B offsets are lattice classes, so folding every blocked run of the A-B map into
the lattice cell (one difference array per cell row) leaves the free ones.
Periods are tried on coarse cells (about 20 across the part's plan), then on
single cells around the best coarse lattices; B offsets are always single cells,
because a twin's free window can be narrower than a coarse cell. Either
sublattice may start at the box corner, since a twin that nests ahead of its
partner can fit one more copy per row. Only improvements in copies per layer are
kept. Planning takes at most a tenth of the remaining time; the best few layouts
are then validated in full and the first valid one replaces the incumbent if it
has more copies. The row, stagger and compaction phases follow and start from it.

Layers need not be identical. One correlation per rotation pair is kept whole, so
its plane at any height gives the offsets at which a copy that much higher would
meet one below. On the densest few plan lattices of each pair the search then adds
a third repeat vector: every layer sits `rise` cells above the last and `(tu, tv)`
across from it. Rises are tried closest first, each with every shift inside one
lattice cell, against every layer within reach of the maps (A over A, B over B, B
over A and A over B). A layer can so sink into the hollows of the one below, as
spheres do, or nest over it without a shift, as cups and chevrons do. Because a
shifted stack can hold more layers, plan lattices with down to half the copies per
layer of the best identical-layer layout are still searched. Layouts are counted
layer by layer, since a shifted layer can lose or gain a row at the walls.

A lattice read from the maps is looser than the part allows: conservative cells
keep copies up to a cell farther apart than each surface needs, which with about
fifty cells across a part is a few per cent of every period. So the search counts
each lattice twice: as found, and in the room it would have if every period gave
up four cells (two contacts of two cells; never half of the period). An
improvement of either count makes a candidate, so the best lattice that needs no
tightening is never lost; coarse periods also stand for the finer ones just below
them. Each candidate is then tightened. Its cells shrink, along all three axes
together and then along each axis alone, by bisection for as long as that adds
copies. The validator accepts or rejects every step on the lattice's corner
cluster: the copies within one period plus twice a copy's reach of the box corner,
which holds a copy of each kind with every neighbour that could meet it.
Candidates are tightened best first, and only the count the validator let through
competes with the incumbent; the whole layout is validated afterwards as before.
Among equal counts the search prefers a B offset, and a layer shift, with free
cells on every side: one pinned in a single cell sits off-centre between its
neighbours and can tighten less. Searching and tightening each take at most a
tenth of the remaining time, and one cluster check at most a sixteenth of that,
because copies a hair past the clearance can take the exact kernel seconds.
The first pair is the exception: its fields and maps cost about a second whatever
the budget (0.6 to 1.3 s on the scoreboard's models), which a tenth of a ten-second
run barely covers, so it may take two seconds, though never more than twice the
share. The floor is time and not an amount of work on purpose: the same fields
take several seconds on one thread, and owing the pair its work whatever the clock
took a copy from six five-second solver tests, whose later phases need that time.
Runs of twenty seconds or more are unchanged; in a ten-second run a part
whose first pair finds nothing (the L prism) reaches its count a second later. At
zero pair clearance contact cannot be validated, so tightening adds nothing there.

The simplified Pryanik in the 400 x 340 x 285 mm box at zero clearance goes from
324 on-edge copies to 336 in 120 s: fourteen 28.4 mm slabs across the 400 mm side,
each holding 12 copies and 12 flipped twins with every wing tucked against the
neighbouring twin (330 in 60 s). Lattices are still found on whole planning
cells, and tightening only shrinks them along their axes, so a layout that needs
a half-cell shift between layers is not found: 66 spheres of 10 mm in a 40.6 mm
cube stay at 64.

A pair is searched only once its fields exist: one raster of the part for each
bounds corner its two rotations use, and as many again grown by a pair clearance,
all at about the same cost. The first of them may therefore take an equal part of
the first pair's time and no more, and a field that runs out of kernel work ends
the phase, since every field is the same mesh at the same pitch. This is for the
exact Pryanik-2 mesh (139,212 triangles of about 0.2 mm): the raster visits at
least 27 cells for a triangle smaller than a cell (751 million units whatever the
pitch), and each of the 129 regions its surface relief pinches off between
boundary cells is classified by a ray against every triangle (48 million units,
0.27 s), so a field ran out of its 1.3 billion units after four seconds and the
phase spent its whole share without a pair searched. It now stops after 1.3 s
(four fields) or 2.7 s (two, at zero pair clearance), and 435 copies come at 12.8 s
of a 60-second run instead of 17. Making those fields affordable was measured and
not kept: the lattice then finds 325 copies at 1 mm and 440 at zero clearance,
against the 435 and 450 of the later phases, and takes twice the time, because
the validator needs 0.4 to 1.1 s for a corner cluster of this mesh and every
tightening check runs out of its third of a second.

## Conservative fields and FFT correlation

Layered double lattices read pair no-fit maps made by FFT correlation of
conservative fields. (Gap filling draws its own cells and tests translations
directly; see Compaction.)

- One physical voxel pitch and a common world grid per field set. The object and
  the container are never normalized into unrelated voxel scales.
- Occupancy is conservative: triangle/cell intersection plus inside classification,
  cavities preserved, any uncertain cell blocked or occupied. Container cells not
  wholly inside the box eroded by the wall clearance are blocked; placed copies are
  dilated by the **full pair clearance**, so pair distances never depend on the wall
  clearance.
- For integer translation `t` the overlap field is `K_R(t) = sum_x B(x) * O_R(x - t)`,
  computed by FFT cross-correlation padded to at least
  `environment_size + kernel_size - 1` per axis. Circular wraparound never creates an
  apparent free placement, and probes against the direct sum check the numerics.
- Before allocating, a phase estimates its fields and FFT buffers, coarsens its own
  pitch until they fit the memory cap, and reports the estimate (the desktop's
  Estimated RAM).
- Fields only propose. Conservative occupancy can reject a valid contact and a zero
  overlap proves nothing: the native validator decides every placement.

The original design also inserted copies one at a time from box-wide correlations:
ranked candidate pages per orientation, rechecks, bounded refinement. Timed box
searches had not reached that phase since compaction's gap filling replaced it, so it
was removed on 2026-11-28 with its pipeline, its cap-renewal controller and the
STL-container search that only it served (STL containers are a Later tier).

## Orientation catalogs

The free catalog begins with the 24 cube rotations, then their compositions with a 45-degree local-Z rotation, then deterministic low-discrepancy unit quaternions. Generate the latter from Halton triples in bases 2/3/5 and the standard unit-quaternion map; record the implementation version and resolved catalog hash. Deduplicate antipodal quaternions. Balanced uses 256 catalog orientations and Thorough 2,048. Sampling is not exhaustive coverage of continuous rotations.

For implementation clarity, use Halton indices starting at 1 and map a triple `(u1,u2,u3)` to `[sqrt(1-u1)*sin(2*pi*u2), sqrt(1-u1)*cos(2*pi*u2), sqrt(u1)*sin(2*pi*u3), sqrt(u1)*cos(2*pi*u3)]` in XYZW order. Sort cube rotation matrices lexicographically, use composition `R_cube * R_z45`, canonicalize signs, and continue sampling until the requested number of unique orientations is reached. Orientation ordering/version is part of deterministic replay.

## Count controller

```text
retain the validated uniform-grid baseline (every permitted rotation whose grid
    has at least as many cells as the incumbent has copies)
with a deadline, in a box:
    validate improving layered double lattices
    validate improving residual-block proposals (depths 1-3)
    validate improving interlocking rows of one rotation, then of a rotation and its twin
    compact, then fill gaps, repack and grow in one more copy in turn while any adds one
return the highest validated count with the actual termination reason
```

Every phase shares the Start deadline and Stop control. Physical block and
interlocking-row trials keep the entry incumbent while testing complete replacement
layouts. Repacking removes and reinserts neighbours and explores equal counts, from one
layout only. The controller does **not** perform randomized restarts, keep several
layouts (see "For later" below) or refine rotations continuously. Extra time can evaluate more candidates but does
not guarantee an improved retained count.

A search ends at its deadline, on Stop, or when no phase has anything left to try
(dense lattices of simple parts end early as `search_stalled`). Memory is the only
resource limit: one cap for the whole run. The candidate, pass, orientation and
cumulative kernel-work caps of each phase, and the recovery that renewed them as
quanta, were removed on 2026-11-28; phases share out the remaining time instead
(lattice planning a fifth, slides half of compaction, insertion the rest). Two work
bounds stay, as constants in the phases they shape: the validator work of
compaction's slides (see above) and the envelope work of an interlocking phase's
row searches (`kRowSearchWork`, also 1.3 billion units), without which mixed rows on
pryanik2 search on for half a minute after their last improvement.
What else stays bounded is a single operation: one geometry query, raster or
correlation keeps the geometry and compute modules' own safety bounds, and one
validation gets 10 s, so one
runaway call ends as an indeterminate proposal rather than taking the whole budget,
and a layout holds at most 4,096 copies. Without a deadline (native tests) only the
grid runs. Publication exposes only strictly higher counts through the existing
count-publication adapter.

### Continued runs

Continue (spec §8.2) is a warm start, not a resumed search. The parent result's
poses are validated in full against the new run's context and offered to the
incumbent before the first phase, so every later phase starts from at least that
count. The controller above then runs unchanged: the grid, lattice, block and
interlocking phases rebuild their own layouts and replace the incumbent only with
one that ranks higher, and compaction, gap filling and one-more-copy insertion
work on whichever layout is the incumbent, normally the parent's. A continued run
therefore spends part of its budget repeating seeded phases; what it adds over the
parent is more time for the phases that work on the incumbent, or a finer pitch.
Nothing else is carried over: no fields, FFT plans, candidate pages or RNG state.

### For later: a search tree of layouts

An idea, not built or measured. Today one layout is improved at a time; the threads
share it and every phase starts from the best one. A chess engine looks at several
lines of play, scores each position, drops the hopeless ones at once and spends its time
on the promising ones. For packing that is a beam search:

- A **position** is a partial or complete layout. A **move** places a copy, or a group of
  copies such as a lattice layer, or takes a few out and refills them (one repacking trial).
- Keep the best few layouts instead of one, extend each with several moves, score the
  results and keep the best few again. Monte Carlo tree search is the variant that
  decides by repeated trials how much time each branch deserves.
- **Score** the room still usable, not only the count: for instance how many translations
  of the part are still free, or how much free space lies in pockets that can hold a
  copy. Two layouts of equal count differ in exactly this.
- **Prune** a branch when its count plus the most that can still fit cannot beat the best
  layout. Free volume over part volume is a safe bound but a weak one for thin parts: it
  allows 735 ribbed plates where 99 are found. An estimate from achieved densities
  prunes more, at the risk of dropping a good branch.

The score is the hard part: it must be cheap enough for thousands of layouts and honest
about waste. Repacking already provides the moves, the count grids and the rule that only
the validator accepts a layout, and a beam would complement it, since each branch is
still filled greedily. A cheap first step is to score equal-count layouts within
repacking, which now accepts every one of them. The next is to start from several
lattices instead of only the fullest. Build more of it only if those two gain copies on
the scoreboard.

## Resource handling

Spec §6.6 governs: estimate the dominant live buffers, fit available memory and keep
the incumbent. Manual pitch is never changed by this implementation.

Every run takes one host memory cap, half of the free RAM at Start or the lower
explicit host-memory cap, and every phase may use all of it. Lattice planning and gap
filling choose cells whose fields and FFT buffers fit under it and report that
estimate before allocating; a phase whose fields cannot fit at any useful pitch is
skipped, and the block and row phases need no fields at all.

Finalization has a separate bounded 30-second allowance for fresh native validation
and saving the retained result; it does not extend search. The desktop response
watchdog includes that allowance plus one second. Actual elapsed time and budget
overrun remain reported. A failed final validation still refuses publication.


## Explicit import repair

Import settings stay in the editor until Start/Save. Inspection does not derive or
reset solver settings. Repair uses immutable source drafts, separate proposed
geometry, and a token checked by explicit acceptance before native preparation.

Welding scans spatial buckets, visits candidate representatives in original order,
and preserves the version-1 representative rule without an all-vertex pair scan.
Closed-surface reconstruction samples half-open triangle scanline parity into a
bounded grid; nested boundaries toggle material and separate regions share one
rigid asset. The locked Manifold LevelSet library reconstructs the interpolated
field at recorded resolution/isovalue, then the full-resolution native analyzer
checks the resulting mesh. This is an approximate new solid requiring acceptance,
not proof of the intended source shape. Thin features, cavities and components
below resolution may disappear. No sampled or certified surface bound is claimed.

Open boundaries, unmatched scanlines, unresolved topology and indeterminate
analysis remain blocked. Grid/work/output limits bound reconstruction. Preview
LOD and packing pitch never modify an accepted repair. Recipe replay, source
preservation and compatibility are defined in [ADR 0020](../spec/decisions/0020-explicit-desktop-repair.md).

## Conservative object envelopes

Desktop Import prepares and accepts an envelope in one native inspection call.
It retains exact source cleanup and frame mapping but skips source solid analysis;
the source draft remains indeterminate and cannot be accepted as a packing solid.
The versioned recipe records this surface-only policy, so reload reproduces the
same source bytes and mesh. Older recipes still replay their original full source
inspection. Full envelope analysis and source enclosure certification remain
mandatory. CLI `--packing-envelope auto --accept-repair auto` selects this policy;
automatic acceptance is rejected for welding and reconstruction.

CGAL Alpha Wrapping uses source bounds diagonal / 60 for alpha and / 2000 for offset, with seed 0. These are automatic preparation policy, unrelated to search pitch. The visitor polls cancellation and bounds refinement steps, Steiner insertions, triangulation cells and queued gates. Output is capped before normal solid analysis. Admission accounts for retained source, generator scratch and bounded output; allocator overhead and process RSS remain outside portable buffer accounting.

Two more bounds cover hostile meshes. Before refining, the wrap covers every source triangle with pieces no longer than three alphas (longest-edge bisection) and builds its search trees over all of them: about 450 pieces and 125 KiB for one triangle that spans the box. Admission counts those pieces the same way and charges 320 bytes each, so many large triangles are refused by the memory allowance instead of exhausting it. And where many pieces overlap, each of the wrap's searches visits all of them, so the build runs CGAL's oracle with every visited piece counted: one billion visits (a few minutes; real models need under ten million) end it with `ENVELOPE_LIMIT`, and a stop request is polled every 4,096 visits. Neither bound changes an envelope that is built.

Independent enclosure checks traverse an envelope BVH against every retained source triangle using exact triangle predicates, reject all boundary contacts, then classify one point per connected source component. Most candidate pairs are split by one triangle's plane; an outward-rounded interval enclosure of each plane normal proves that strict side test with one interval dot product per vertex, and every other pair takes the exact triangle relation. Vertex-only containment cannot pass a triangle crossing a concavity. Accepted and quantized envelopes must have no excluded cavity shells: otherwise surface enclosure would not imply material enclosure. Disconnected source components are checked separately. Finite source defects may remain inside the envelope; no manifold requirement is imposed on exported source triangles.

Packing uses the full envelope. Export rereads immutable source triangle ranges, checks exact expected float32 transforms, validates quantized envelopes with the existing placement validator, and checks source enclosure again. No display mesh or search field can authorize placement or export.

Export import, enclosure and kernel-work limits apply per staged copy, the same allowance one user import of the mesh gets; a shared cap made layouts beyond about seven enveloped copies unexportable. Each copy is still imported, enclosure-certified and contained individually, and every pair whose quantized bounds are not strictly separated is checked exactly. Checked copies stay cached within a quarter of the memory allowance, so neighbour pairs reuse them instead of re-importing identical bytes. The cache is optional memory: any reservation that does not fit first evicts the least recently used copy not being paired, so caching never fails an export that fits without it, and an evicted copy is reread.

A copy's own checks (reimport, cavity, enclosure, containment) do not involve other copies, so after copy 0 they run ahead in batches, one worker thread per copy. Each worker has its own budget: all remaining kernel work and a slice of free memory sized from copy 0's peak plus its staged reads, all leased by the export budget, which keeps one copy's peak free for pairing. Readers, pair checks, work accounting and the verdict stay on the calling thread in copy order, pairing one batch while the next runs. A copy is checked again on the calling thread whenever its worker exhausted its slice, threw or was stopped, its result did not fit free memory, its held copy was freed, or its work no longer fits in turn. Under memory pressure held copies go first, then the running batch is stopped and given up, and only then are cached copies evicted, so cache contents, rereads, work and the report match a serial export for every memory allowance. Pryanik's 429 enveloped copies export in about 95 s on eight threads, against 13 minutes serially before the plane filter.

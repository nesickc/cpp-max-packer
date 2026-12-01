# SpectraPack guide

SpectraPack fits as many copies of one 3D-printed part as it can find room for in a
box. Every copy keeps the part's real size, and every packing it shows has been checked
copy by copy. This guide opens from **Guide** in the app's header and works offline.

## 1. Import the part

- Choose the STL's **Source units** (millimetres, inches or a custom scale), then click
  **Import STL** or drop one STL file on the window. Import never changes your file.
- Check the dimensions and the geometry report. Packing starts only once the part's
  geometry is accepted; **Prepare for packing** builds the envelope when it is not.
- SpectraPack packs an outer **packing envelope** of the part: a closed shell that
  encloses every triangle of your model. Closed recesses and inner cavities are filled
  in, so parts that could nest into each other may pack less tightly. Your original
  model is kept and is what the STL export writes.

## 2. Set the box

- Pick a **Box preset** or type the box's inside **Width**, **Depth** and **Height** in
  millimetres. Z is up. A preset only fills the three fields; they stay editable.
- Presets are the carrier's published sizes. Only the 10 kg interior was measured, so
  measure your own box.
- **Size tolerance** (default 0.1 mm) lets the packing exceed each box dimension by at
  most that much, so a part that fits exactly is not rejected for a rounding hair.

## 3. Clearances and rotations

- **Between copies** is the smallest gap allowed between two copies; **To walls** is the
  smallest gap to the box. Both are in millimetres and may be zero: zero allows touching,
  never overlap. Leave room for print tolerances and for getting parts in and out.
- By default each copy may take any of the 24 right-angle rotations. **Include 45°
  turns** adds turns of 45° about X, Y and Z (96 orientations); give the search more time
  when you use it.

## 4. Search

- **Voxel pitch** sets how finely the search samples the part. A finer pitch can find
  tighter packings but needs more memory and time. It never changes the part's size.
- **Search budget** is the time a Start may use, preparation included.
- **Advanced settings**: CPU threads (by default up to four), a memory ceiling
  (by default half the available RAM) and the search seed.

## 5. Start, Stop and Continue

- **Start packing** begins a new search. The count under **Best found** rises as better
  packings are found; each one shown has passed the full check.
- **Stop & keep** ends the search early and keeps the best packing so far.
- **Continue** gives a finished, stopped or reopened result more time. Its copies are
  checked again and the search carries on from them, so the count can rise but never
  fall. Box, tolerance, clearances and rotations stay those of the result; to change
  them, use Start.
- The panel under the viewer shows the pitch, threads, estimated memory, remaining
  budget and the time since the count last rose. If that time keeps growing, more
  budget is unlikely to help.
- Import, envelope creation and exports show their progress there too, with **Cancel**.

## 6. Look at the result

- Drag to orbit, right-drag to pan, scroll to zoom. **Fit view** frames the box.
- **Geometry** switches between **Original**, **Packing envelope** and **Overlay**.
- **Box** sets the box's transparency; **Clip Z** cuts the view at a height to see
  inner layers.
- **Inspect copies** selects one copy to see its position and rotation, hide it or
  isolate it. Hiding and clipping change the view only, never the result.

## 7. Save and open

- **Save project** writes the current `.spectrapack` file; **Save as…** always asks for a
  name. A project holds the part, your settings and the result, and can be moved to
  another folder or computer.
- **Open project** checks the file and the result's copies again before showing them.
  **New** starts an empty project.

## 8. Export

JSON and STL exports each write a new `SpectraPack-export-…` folder inside the folder
you choose. **Show in folder** then opens what was written in Explorer.

- **Export result JSON**: every copy's position and rotation in millimetres, with the
  part it refers to. This is the primary result.
- **Export packed STL**: one STL with every copy placed, written from your original
  model, plus a small JSON with each copy's triangle range. STL stores coordinates with
  limited precision, so SpectraPack reads the written file back and checks every copy
  again. If the rounding breaks a clearance, the STL is not written: raise the
  clearance and pack again. The result stays valid and its JSON export still works.
- **Export view PNG**: the viewer as shown, to a file you name, with a `.png.json` beside it recording the
  count and settings.

## What a result means

A result is the **best found** packing for your settings and budget, not a proof that no
better packing exists. Another run or a longer budget may find more.

It is checked for geometry only: no two copies overlap, every copy is inside the box,
and the clearances you set are kept. It says nothing about printability, strength,
stability under gravity, packaging or shipping, whether the parts can be put in through
the box opening, or whether interlocked parts can be taken apart.

## Limits

- One STL of up to 256 MiB; projects up to 2 GiB. Containers are boxes.
- A packed STL of hundreds of copies can be several gigabytes and take minutes to check.
- Timed searches depend on the computer and on what else it is doing: the same settings
  can give a different count on a busy machine.

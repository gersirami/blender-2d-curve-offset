# Unofficial Custom Build: Blender 5.3.1 + Offset Curve (Clipper2)

> **Unofficial, non-affiliated build.** This is a community fork of Blender
> 5.3.1. It is **not** affiliated with, endorsed by, or associated with the
> Blender Foundation or the Blender project. It is provided as-is, without
> warranty of any kind.

## What this build adds

A new **"2D Curve Offset"** Geometry node (API id `GeometryNodeOffsetCurve`)
that offsets 2D curves by a distance, using the
[Clipper2](https://github.com/AngusJohnson/Clipper2) offset algorithm.

**Inputs**

| Socket        | Type              | Description                                                                    |
| ------------- | ----------------- | ------------------------------------------------------------------------------ |
| `Curve`       | Geometry (Curve)  | The 2D curve to offset.                                                        |
| `Offset`      | Float (distance)  | Distance to offset. Can be a field (per-curve / per-instance).                 |
| `Group ID`    | Int               | Curves sharing a Group ID are offset together as one shape (hole + nesting).   |
| `Mode`        | Menu              | **Single Sided** (one parallel curve) or **Double Sided** (outline on both sides). |
| `Join`        | Menu              | **Round / Bevel / Miter / Square** corner treatment.                           |
| `End`         | Menu              | **Round / Square / Butt** end caps (open curves, Double Sided).                |
| `Miter Limit` | Float (factor)    | Max miter extension relative to the offset distance.                           |
| `Arc Tolerance` | Float (distance) | Max deviation of round arcs from their polyline approximation.                 |

**Output**

- `Curve` (Geometry).

## Downloads

- Release `v5.3.1-offset-curve-alpha1`:
  <https://github.com/gersirami/blender-2d-curve-offset/releases/tag/v5.3.1-offset-curve-alpha1>
- Portable Windows (x64) archive: `blender-5.3.1-offset-curve-alpha1-win64.zip`
- All releases: <https://github.com/gersirami/blender-2d-curve-offset/releases>

> Builds are **unsigned**; Windows SmartScreen may warn about an unrecognized
> publisher. Verify the SHA-256 checksum published on the release page before
> running the binary.

## Licensing & credits

- **Blender** — GNU General Public License (see the *License* section below and
  <https://www.blender.org/about/license>).
- **Clipper2** (v3.0.0, by Angus Johnson) — [Boost Software License 1.0
  (BSL-1.0)](https://www.boost.org/LICENSE_1_0.txt), a permissive OSI-approved
  license. Upstream: <https://github.com/AngusJohnson/Clipper2>. See
  `extern/clipper2/LICENSE` and `extern/clipper2/README.blender`.
- When distributing compiled builds, include the BSL-1.0 license text
  (`extern/clipper2/LICENSE`) alongside Blender's GPL license.

## Build

Built for **Windows x64** with **C++20**, **MSVC**, and **Ninja**. The source
is a 5.3.1-based fork; the only additions are the `2D Curve Offset` node and the
vendored `extern/clipper2/` library.

---

<!--
Keep this document short & concise,
linking to external resources instead of including content in-line.
See 'release/text/readme.html' for the end user read-me.
-->

Blender
=======

Blender is the free and open source 3D creation suite.
It supports the entirety of the 3D pipeline—modeling, rigging, animation, simulation, rendering, compositing,
motion tracking and video editing.

![Blender screenshot](https://code.blender.org/wp-content/uploads/2018/12/springrg.jpg "Blender screenshot")

Project Pages
-------------

- [Main Website](https://www.blender.org)
- [Reference Manual](https://docs.blender.org/manual/en/latest/index.html)
- [User Community](https://www.blender.org/community/)

Development
-----------

- [Build Instructions](https://developer.blender.org/docs/handbook/building_blender/)
- [Code Review & Bug Tracker](https://projects.blender.org)
- [Developer Forum](https://devtalk.blender.org)
- [Developer Documentation](https://developer.blender.org/docs/)


License
-------

Blender as a whole is licensed under the GNU General Public License, Version 3.
Individual files may have a different but compatible license.

See [blender.org/about/license](https://www.blender.org/about/license) for details.

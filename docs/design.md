# epaper-image design

This document explains how epaper-image turns an image into rows of ink codes
for an e-paper panel: the colour model it works in, the algorithm of each
stage, the fixed-point arithmetic that makes the output identical on every
target, and how the per-panel tables are produced. It is written for someone
who wants to understand, review or modify the library. The API reference is
the Doxygen in `include/epaper_image.h`. This document covers what the code
behind it computes and why.

## Overview

The library has three streaming objects. All three use only memory that the
caller provides:

- the **resampler** (`src/epi_resampler.c`) accepts source rows of 8-bit sRGB
  at any size and produces panel-sized rows of 8-bit sRGB, cropped, scaled
  and placed on a background;
- the **converter** (`src/epi_converter.c`) accepts panel-sized rows of 8-bit
  sRGB and produces rows of ink codes, one per byte;
- the **preview reducer** (`src/epi_preview.c`) accepts rows of ink codes and
  produces an RGB preview of what the panel will show, at the same or a smaller
  size.

A caller pushes each source row into the resampler and pushes every row the
resampler pops into the converter. Every row the converter pops goes to the
reducer, to `epi_pack_row` to make the bytes the panel is sent, or to both.

None of the three objects allocates memory. Each validates its configuration in
init and uses only integer arithmetic in its per-pixel loops. After init, the
only floating point is the resampler's vertical weights, which are computed in
deterministic double once per output row.

Inside the converter the work is split into stages that the code's comments
label S1 to S7:

| stage | what it does | consumes | produces |
|---|---|---|---|
| S1 source | sRGB8 to linear light, CIE Y and L\*src; adaptation degree; panel XYZ and ink-relative CIELAB | one pixel | L\*src, ink-relative CIELAB |
| S2 base | separable Gaussian blur of L\*src | L\*src in a (2r+1)×(2r+1) window | base L\* |
| S3 tone and detail | tone curve on the base, local detail added back | L\*src, base | new L\* |
| S4 colour | vibrance on a\*b\*, veil on L\* | CIELAB | CIELAB |
| neutral cast | the panel's a\*b\* offset for greys, by L\* | CIELAB | CIELAB |
| cast field | the panel's a\*b\* offset away from the grey axis, by the colour in the hull; runs S5 itself | CIELAB | XYZ inside the ink hull |
| S5 gamut | in-gamut test in XYZ; out-of-hull pixels moved onto the hull | CIELAB | XYZ inside the ink hull |
| S6 target | XYZ to linear sRGB | XYZ | target t |
| S7 error diffusion | nearest ink, damped serpentine Floyd–Steinberg | t and the diffused error | ink index |

S1 to S6 are the **rendering intent**: a per-pixel mapping (apart from the
blur in S2) from source colour to a target colour that the panel can
reproduce on average. S7 is the **ditherer**: it chooses one ink per pixel so
that areas average to the targets. A final step maps ink indices to ink codes.

S2 needs r rows below the current one, where r is the blur radius. Output
therefore lags input by r rows (18 on the EL133UF1). See
[Streaming and output](#streaming-and-output).

A panel is either a **colour panel** (for example the EL133UF1, a six-ink
Spectra 6 glass) or a **grey panel** (2 to 16 grey levels, for example the
GDEY075T7 in its mono and 4-grey modes). Grey panels run the same pipeline,
with every chromatic stage reduced to lightness. S1 computes only L\*src.
There is no adaptation, vibrance, neutral cast or hull. The target is a single
luminance, and S7 works in one channel with a coverage toe ahead of it (see
[S7 on grey: coverage toe](#s7-on-grey-coverage-toe)). The panel's tables store
which kind of panel it is (`kind` in `struct epi_panel_tables`). At each push
and pop the converter branches on `kind` to call the colour or grey row
functions.

## Colour model

### Measured inks

A panel is described by its inks (`epi_ink_t`). Each ink has a `code`, which is
the value sent to the panel, and two sRGB8 colours. The `nominal` colour is used
for nominal previews and by a colour panel's init to check which ink is white.
The `measured` colour is what the panel actually shows. Everything the library
computes uses the measured colours: the gamut, the matching, the diffused error
and the measured preview. The EL133UF1's inks, in matching order, are:

| ink | code | measured sRGB8 |
|---|---|---|
| black | 0 | (59, 62, 62) |
| white | 1 | (190, 200, 200) |
| yellow | 2 | (203, 189, 66) |
| red | 3 | (137, 50, 41) |
| blue | 5 | (60, 108, 177) |
| green | 6 | (87, 125, 107) |

Code 4 is unused on that glass. The order matters. The ditherer works in this
index space, and a matching tie goes to the lowest index.

This model of the panel has known limits. On the EL133UF1 an isolated dot
reflects less light than its share of the area predicts. The colour inks' chroma
is also likely under-measured. Preview colours are therefore estimates.

The sRGB EOTF converts measured colours to linear light. The 4-decimal
IEC 61966-2-1 matrix then converts linear light to XYZ:

```
c   = u / 255
lin = c / 12.92                     for c ≤ 0.04045
      ((c + 0.055) / 1.055)^2.4     otherwise

    [X]   [0.4124 0.3576 0.1805] [R]
    [Y] = [0.2126 0.7152 0.0722] [G]
    [Z]   [0.0193 0.1192 0.9505] [B]
```

The library uses the matrix's row sums, (0.9505, 1, 1.0890), as the D65 white.
sRGB white therefore maps exactly onto it, with Y = 1. All XYZ in the library is
relative to source white Y = 1. In the hot path both steps use constant tables
in `src/epi_srgb.c`: a 256-entry Q16 EOTF table and the matrix in Q16.

### Paper white and the ink hull

The **white ink** W (the ink with the largest measured Y) is paper white. The
**black ink** B (the smallest Y) is the panel's black. Seen from a normal
viewing distance, a dithered area is an area-weighted mix of the inks' light.
The colours the panel can reproduce on average are therefore exactly the convex
combinations of the inks' XYZ, which form their convex hull. For the EL133UF1
that hull has 8 faces. The hull is the gamut that S5 maps into.

### Ink-relative CIELAB and OKLab

Both perceptual spaces are computed relative to the white ink rather than to
D65. The paper is therefore the reference white of the image.

**CIELAB** uses W as the reference white (Xn, Yn, Zn) = W, so the white ink
is (100, 0, 0):

```
f(t)  = cbrt(t)                     for t > (6/29)³
        t / (3·(6/29)²) + 4/29      otherwise
L*    = 116·f(Y/Yn) − 16
a*    = 500·(f(X/Xn) − f(Y/Yn))
b*    = 200·(f(Y/Yn) − f(Z/Zn))
```

L\*src, the source lightness used for the blur and the tone curve, is the
exception. It is L\* of the source Y with white Y = 1, before any mapping to
the panel.

**OKLab** (Ottosson) is used by the ditherer. It is made ink-relative by
dividing linear sRGB by the white ink's linear sRGB w before the first
matrix, so the white ink maps to (1, 0, 0):

```
OK(x) = M2 · cbrt(M1 · (x ⊘ w))
```

M1 (linear sRGB to LMS) and M2 (LMS′ to OKLab) are Ottosson's. The cube root
is signed, so working values outside [0, 1] are defined. The tables fold the
division into the first matrix: `lin_to_lms` = M1·diag(1/w),
`lms_to_oklab` = M2.

### Bradford adaptation and black-point compensation

S1 maps source XYZ to panel XYZ by two candidate transforms, blended per
pixel.

The **adapted** transform is media-relative colorimetry, as in ICC. It first
applies a Bradford chromatic adaptation A from D65 to the white ink's
chromaticity (destination white W/W_y, so Y is unchanged). It then applies
per-component black-point compensation, which maps source black to B and
adapted source white to W:

```
A          = Bradford(D65 → W / W_y)
k          = (W − B) ⊘ (A · white_D65)          per component
to_panel(s) = diag(k) · A · s + B
```

The **unadapted** transform applies no chromatic adaptation. It scales source
XYZ uniformly to the inks' luminance range and adds the black ink:

```
bpc(s) = (W_y − B_y) · s + B
```

The blend by an adaptation degree D in [0, 1] is linear in XYZ:

```
panel = D · to_panel(s) + (1 − D) · bpc(s)
      = (D · M_adapt + (1 − D) · M_bpc) · lin + B
M_adapt = diag(k) · A · M_srgb
M_bpc   = (W_y − B_y) · M_srgb
```

Both matrices are folded with the sRGB matrix so they act on linear sRGB
directly (`lin_to_panel_adapt`, `lin_to_panel_bpc`). At D = 1 source white
maps exactly to the white ink. To keep this true in Q16, each quantised row of
`lin_to_panel_adapt` is adjusted so that its sum is exactly W − B. Without this,
rounding could put source white one LSB outside the hull's white vertex. At
D = 0 source white has the white ink's Y and D65's chromaticity, apart from the
black ink's offset. How D is chosen per pixel is
described under S1.

### What a panel holds

`epi_panel_t` is const data. It has a name, the native size, the inks, the
detail blur σ, a list of named presets with the default first, a pointer to the
derived tables (`src/epi_panel_tables.h`) and an ID (see [Panel ID](#panel-id)).
The σ (`detail_sigma`) is for information only: the code runs the kernel in the
tables. The tables pointer points at an `epi_panel_tables_t`, which stores what
both kinds read: the kind, the ink count and the detail kernel (Q15 taps −r..r).
That struct is the first member of the kind's own struct, `epi_colour_tables_t`
or `epi_grey_tables_t`. The code casts to the right one once at the top of a
function, so the split adds no cost to a pixel loop. A colour panel's struct
also stores:

- W and B in XYZ (Q16);
- `lin_to_panel_adapt` and `lin_to_panel_bpc` (Q16);
- `xyz_to_lin`, the inverse of the 4-decimal sRGB matrix (Q16);
- `lin_to_lms` and `lms_to_oklab` (Q16);
- up to 32 hull faces, each a unit outward normal (Q16) and offset (Q32);
- L\*min and L\*max, the neutral interval of the hull (Q8);
- the cusp L\* at each integer hue degree, 360 entries (Q8);
- each ink's linear sRGB and ink-relative OKLab (Q16);
- n̂ = w/|w|, the white ink's direction in linear sRGB (Q16);
- the neutral-cast offsets, a\* and b\* at each integer L\* 0..100 (Q8), and
  whether the panel has them (`has_neutral`; see [Neutral cast](#neutral-cast));
- the cast field's first node and node counts, a pointer to its a\*, b\* offsets
  (Q8 in int16) and whether the panel has one (`has_cast_field`; see
  [Cast field](#cast-field)). The offsets are not part of the struct.

A grey panel's struct holds instead each level's Y relative to the lightest
(`level_y`, Q16) and the decision thresholds between levels (`level_thr`,
Q16). On a 64-bit host the colour tables are 2,536 B and the grey tables 260 B.
A panel has at most 16 inks and a kernel radius of at most 32.

Both kinds of table can be generated offline by `tools/panelgen` and committed
as C source (`src/panels/<panel>.c`); see [Panel tables](#panel-tables). They
can also be built at runtime. `epi_colour_panel_init` builds colour tables (see
[Colour panels from inks](#colour-panels-from-inks)), and `epi_grey_panel_init`
builds grey tables (see [Grey panels](#grey-panels)).

## Rendering intent

The rendering intent (S1–S6, `src/epi_intent.c`) maps each source pixel to a
target in linear sRGB that lies inside the ink hull. It is controlled by an
`epi_intent_t` of six knobs, validated in init:

| knob | range | effect |
|---|---|---|
| `tone` | 0..1 | blend between black-point-compensated lightness (0) and a midtone curve (1) |
| `detail` | 0..1 | share of local lightness detail kept around the tone-mapped base |
| `adapt` | 0..1 | adaptation to paper white below the highlights |
| `vibrance` | 0..3 | chroma gain sparing near-neutrals and skin; 1 is off |
| `veil` | 0..3 | how far below paper white source white is placed, in L\* units; 0 is off |
| `lift` | 0..20 | L\* added to lower midtones, fading to nothing by L\* 82 and sparing saturated colours; 0 is off |

Init turns the intent into fixed-point data in the converter's context: the
tone and gain tables (S3), and adapt, vibrance, veil and lift in Q16, Q16, Q8 and Q8.

Below, ss is smoothstep:

```
ss(x, lo, hi) = 3u² − 2u³,   u = clip((x − lo) / (hi − lo), 0, 1)
```

### S1: source colour

The EOTF table converts each pixel's sRGB8 to linear light (Q16). The Y row of
the sRGB matrix then computes Y. L\*src is L\* of that Y with white
Y = 1, in Q8.

The adaptation degree is then

```
D = adapt + (1 − adapt) · ss(L*src, 75, 95)
```

so D equals `adapt` in shadows and midtones and rises to 1 over L\*src 75 to
95. Highlights are always fully adapted. Source white maps exactly to paper
white, and the white ink alone reproduces it. Below the highlights,
`adapt` = 1 renders neutrals in the paper's own tint (media-relative), and
`adapt` = 0 keeps their D65 chromaticity, compressing only luminance.

The panel XYZ is computed as

```
panel = M_bpc·lin + D·(M_adapt·lin − M_bpc·lin) + B
```

in Q32, and converted to ink-relative CIELAB (Q8). The ratios X/Xn, Y/Yn,
Z/Zn use init-time reciprocals round(2^40/W) instead of a per-pixel division.

The colour converter stores the source row as sRGB8. It repeats this stage when
it computes the row's output, and uses the L\*src that the push computed (see
[Streaming and output](#streaming-and-output)). With `low_memory` it computes
L\*src again with the same code, so the two values agree exactly.

**Lift.** The lift raises a pixel's lightness in S3. The pixel's colour has to
rise with it, or lifted areas lose colour: unchanged a\* and b\* look washed
out. So where `lift` > 0, the source colour is first scaled at constant
chromaticity to the lifted lightness. Here P is the lift curve of S3 and s is
the colour's share of the lift:

```
s   = 1 − ss(C*, 12, 32)
L'  = L*src + s · (P(L*src) − L*src)
lin ← min(lin · ((L' + 16) / (L*src + 16))³, 1)
```

C\* is computed from the panel CIELAB before scaling, and the panel CIELAB is
then recomputed. The share exists because of how a saturated colour is drawn.
An ink is about as light as that colour can be at full chroma, and the red ink
is only L\* 43.9. Below the ink's lightness, detail is drawn as black dots on
the ink. Above it, only white dots can make the area lighter. White dots stand
out far more against the ink, as visible pixelation, and they replace the dark
dots that form the texture. Saturated
colours therefore keep their lightness and colour, and only colours of lower
chroma lift. The clamp keeps linear light in the range S1's arithmetic assumes.
D and the L\*src used below are still those of the unscaled pixel.

### S2: base

The base is a Gaussian blur of L\*src, separable, with σ = `detail_sigma` in
panel pixels and radius r = ⌈3σ⌉. The kernel is sampled, normalised and
rounded to Q15. The centre tap absorbs the rounding residual, so the taps sum
to exactly 2^15:

```
w_i  = exp(−i² / (2σ²)),  i = −r..r
tap_i = round(w_i / Σw · 2^15),  tap_0 += 2^15 − Σtap
```

The horizontal pass runs on each row as it is pushed. The vertical pass runs
when the row's output is computed. Each pass accumulates in int32 and rounds
once (shift by 15) back to an int16 Q8 L\*. Edges are replicated. The
horizontal pass clamps the column index, and the vertical pass repeats the
edge row's pointer.

σ is tied to viewing distance. The base separates detail finer than about σ
from the broad tonal layout of the image. σ is therefore set per panel in panel
pixels, and it scales with pixel pitch. The EL133UF1 uses σ = 6 (about 150 dpi)
and the GDEY075T7 σ = 5 (about 124 dpi), both close to 1 mm on the glass.
Truncating at 3σ drops 0.27% of the Gaussian's weight. Compared with a 4σ cut,
it makes r a quarter smaller, and with it the row lag and the ring buffers.

### S3: tone and detail

The panel's lightness range is [L\*min, L\*max] ([35.14, 100] on the
EL133UF1), so source lightness has to be compressed. The tone curve T maps
source L\* to panel L\*, and is a blend of two curves.

**T0, black-point-compensated lightness**, compresses luminance linearly
between the inks' Y:

```
Y(L)  = f⁻¹((L + 16) / 116)
T0(L) = 116 · f((Y(L) · (W_y − B_y) + B_y) / W_y) − 16
```

**M, the midtone curve**, is the identity above a knee K and a cubic Hermite
below it, from (0, L\*min) with slope 0.15 to (K, K) with slope 1:

```
M(L) = L                                                  for L ≥ K
M(L) = h00·L*min + h10·0.15·K + h01·K + h11·K             for L < K
       τ = clip(L/K, 0, 1)
       h00 = 2τ³ − 3τ² + 1    h10 = τ³ − 2τ² + τ
       h01 = −2τ³ + 3τ²       h11 = τ³ − τ²
K    = max(60, L*min / (1 − 0.3371))
```

M keeps midtones and highlights at their source lightness and applies the
compression in the shadows. The Hermite is monotone when the
Fritsch–Carlson condition (0.15/δ)² + (1/δ)² ≤ 9 holds, where
δ = (K − L\*min)/K is the secant slope. That needs δ ≥ sqrt(1.0225/9) ≈ 0.33706,
and 0.3371 is slightly above it. For any black up to L\*min ≈ 39.77 the knee is
60. A lighter black (low-contrast grey glass) moves the knee up just enough
to stay monotone. Wherever K = 60, the curve is unchanged. There is no valid
knee once K reaches 100, at L\*min ≥ 66.29 (a contrast below about 2.8:1).
Init rejects such a panel.

The tone curve is

```
T(L) = (1 − tone) · T0(P(L)) + tone · M(P(L))
```

**P, the lift**, brightens the lower midtones:

```
P(L) = L + lift · ss(L, 0, 35) · (1 − ss(L, 45, 82))
```

The weight is 1 between L\* 35 and 45 and fades to 0 by L\* 82, so black and
the highlights keep their curve and source white still reaches paper white. A
streaming converter can only use a fixed curve, which needs no image
statistics. Dark images gain most from this one, and bright ones stay as they
are. P is part of T, not a change to L\*src before the blur. This way `detail`
controls its effect on local contrast, as it does for the rest of T. Applied to
L\*src, its slope would scale local contrast directly (1.34 to 0.68 at `lift`
8). That would add grain in the shadows and lose texture in the upper midtones.
P is monotone as long as its slope stays positive where the weight falls most
steeply, at about 0.04 per L\*. That stops being true near `lift` = 24.7, hence
the range 0..20. A colour gets the share s of the lift (S1). Its L\* blends
between the result with P and the result without it. The context therefore
stores a second pair of tables at `lift` 0, which are filled for a colour panel
with `lift` > 0. Grey has no chroma, so s is 1 and grey never uses those tables.

**Detail.** Applying T pixel by pixel would scale local contrast by T′ along
with the global range. Instead T is applied to the base, and the pixel's
deviation from the base is added back with a gain between T′ and 1:

```
T′(b) = (T(b + 0.001) − T(b − 0.001)) / 0.002
g(b)  = T′(b) + detail · (1 − T′(b))
L*    = T(base) + g(base) · (L*src − base)
```

At `detail` = 0 this is, to first order, the tone curve applied pointwise.
At `detail` = 1 local detail keeps its source amplitude around the
tone-mapped base. a\* and b\* are those of the S1 panel colour, unchanged.

Init evaluates T and g in double at 401 knots, base L\* = 0, 0.25, …, 100,
and stores them as `tone_t_q8` (Q8) and `tone_g_q16` (Q16). Per pixel the
base is clamped to [0, 100] for the lookup, both tables are interpolated
linearly between knots, and the product g·(L\*src − base) uses the
unclamped base.

T0(0) is L\* of B_y relative to W_y: 34.74 on the EL133UF1, slightly below
L\*min. The L\* clamp in S5 brings the deepest shadows into the neutral
interval.

### S4: vibrance and veil

**Vibrance** is a chroma gain that spares near-neutrals and skin. In
ink-relative CIELAB, with chroma C and hue h:

```
C    = hypot(a*, b*)
h    = atan2(b*, a*)  in degrees, [0, 360)
skin = ss(h, 10, 25) · (1 − ss(h, 60, 75)) · (1 − ss(C, 30, 45))
w    = ss(C, 4, 14) · (1 − skin)
(a*, b*) ← (a*, b*) · (1 + (vibrance − 1) · w)
```

The gain fades in between C 4 and 14, so neutrals stay neutral. The skin
weight covers hues 10° to 75° (fully between 25° and 60°) at chroma up to 30,
fading out by 45. Skin tones therefore keep their chroma, while saturated
oranges are still boosted. The stage is skipped when `vibrance` is 1 (in Q16).

A uniform saturation gain amplifies the slight warm cast of a near-white sky
into yellow dots, and it reddens skin. This gain therefore fades near neutrals
and spares skin hues. Skin tones fall at ink-relative CIELAB hues of about 22° to 56°.

**Veil** lowers the highlights:

```
L* ← L* − veil · ss(L*, 90, 100)
```

so source white maps to `veil` L\* below paper white. It is rendered as a light
dither rather than bare paper. L\* below 90 is unchanged. The stage is skipped
when `veil` is 0.

A clipped sky renders as bare paper beside sparse dots in the colour just below
the clip, so the clip's contour shows. A `veil` of about 1 hides the contour
under a light dot field. But the same dots look like spots on areas that are
meant to be white, such as a page background. Every preset therefore sets
`veil` to 0. It is an option for images with clipped highlights.

### Neutral cast

A colour panel can have an offset to the a\* and b\* of its greys. Where it has
one, the S4 colour (L\*, a\*, b\*) becomes

```
s        = 1 − ss(C*, 12, 32)
(a*, b*) ← (a*, b*) + s · n(L*)
```

where C\* is computed from the S4 colour and L\* is unchanged. n is a table of
a\*, b\* pairs at integer L\* 0..100 (Q8). Init builds it from up to 16 knots
(`epi_neutral_knot_t`). It is linear in L\* between knots and zero outside the
first and last. Per pixel L\* is clamped to [0, 100] and n interpolated linearly
between entries. s is the same function as the lift's share in S1.

On the EL133UF1 the near-neutral greys are mixed from coloured inks. On the
glass they look yellow-green, most strongly around L\* 58. The ink model
predicts them to be neutral. The error comes from how the sparse minority dots
develop, which the ink table cannot describe. An offset to the target's a\* and
b\*, by lightness, makes them look neutral. Its knots come from photos of grey
ramps and nulling charts, and from blind nulling picks on the panel.

- n is indexed by the final L\*, after tone, lift and veil. The dot mix on the
  glass, and so the cast, depends on the target's lightness, not the source's.
- Saturated colours are not changed. The offsets were found on greys, and a
  saturated colour is drawn mostly in its own ink. The share fades the offset out
  between chroma 12 and 32.
- The EL133UF1's offset is zero from L\* 93.4. Near white a grey is paper with a
  few dots, and the offset would add sparse blue dots there, which look like
  grain.
- It is a property of the panel, not a knob of the intent. It corrects the
  glass, so it applies to every preset and every image.

### Cast field

A colour panel can also have an offset for colours away from the grey axis. It
is a grid of a\*, b\* pairs g over ink-relative CIELAB (`epi_cast_field_t`),
with nodes 5 apart on each axis, interpolated trilinearly. Where a panel has
one, the neutral cast and S5 of a pixel become

```
q = S5(S4 colour)                      the intended colour, in the hull
C*(q) ≤ 2:        the target without the field
P = q + n(L*q) + g(q′)                 q′ is q with its chroma reduced by 2
P in the hull:    the target is P
otherwise:        M = the cusp move of P
                  v = 1 − ss(|M − P|, 0, 4)
                  T = p + v · (P − p)  p is the target without the field
                  the target is S5(T)
```

Here n is the neutral-cast offset, applied in full. M is the result of the
**cusp move**, the gamut-mapping move of [S5](#s5-gamut-mapping), applied to P.
|M − P| is the CIELAB distance. A q′ beyond the grid uses the nearest edge's
offsets.

On the EL133UF1 most mixed colours have the same shift that the neutral cast
corrects on greys. On the glass, a dithered mix of several inks looks 5 to 9 b\*
yellower than the area mix of its inks. A colour drawn in nearly one ink does
not. For each intended colour, the field stores the offset that moves it back
to its place relative to the grey of the same L\*.

- The field is indexed by q, the colour after gamut mapping. The shift depends
  on the ink mix, and q decides the mix. Chroma before S5 does not decide it. A
  saturated source that the hull compresses is drawn in much the same mix as a
  grey, and has a grey's shift. That is also why n is applied in full here and
  not faded by the S4 chroma.
- g is zero on the grey axis and q′ drops 2 of chroma, so every colour within
  chroma 2 of the axis is left to the neutral cast alone. A source grey lands
  within chroma 1.6 of the axis after partial adaptation, so greys keep the bits
  they have without the field.
- A P outside the hull is a colour the inks cannot make. Gamut-mapping it as
  asked would keep its hue at the cost of chroma. Saturated reds lose chroma and
  pinks turn to a grey-purple dither. So the offset fades out with the distance
  by which P lies outside the hull. From a distance of 4 the pixel is the one
  the panel produces without the field. On the EL133UF1 the saturated reds and
  magentas are therefore not corrected: chroma is kept in preference to hue.
- The cost is a second gamut map for the pixels whose S4 colour is outside the
  hull, and up to two more cusp moves where P is: on photographs about twice the
  cusp moves per pixel. On an ESP32-S3 that is 1.2 to 1.3 times the frame time
  on most photographs, and 1.76 times on one with much saturated colour near the
  hull's surface.
  The cusp move of P only measures |M − P|, so it stops as soon as its
  bisection is sure to land 4 or more away.
- Like the neutral cast it is a property of the panel, not a knob of the intent.
  Because of its cost a conversion can leave it out
  (`epi_config_t.skip_colour_correction`): the pixel then takes the path of a
  panel without a field, so the output and the time are those of that panel.

The EL133UF1's field is computed from photos of charts of the library's own
dithers. Each colour's shift is its measured colour minus the area mix of the
solid inks in the same photo. The shifts are smoothed over CIELAB. A node's
offset is the shift at the grey of its L\* minus the shift at the node's colour,
so that a colour ends up as far from that grey as intended. The nodes span
L\* 30 to 100, a\* −20 to 50 and b\* −50 to 70, which covers the hull.

### S5: gamut mapping

The CIELAB colour is converted back to XYZ with W as reference white, and
tested against every hull face:

```
inside  ⇔  n_f · xyz + d_f ≤ 0  for every face f
```

in exact integer arithmetic (Q16 normal × Q16 XYZ + Q32 offset). Pixels
inside the hull are left unchanged. A pixel outside is moved along a straight
line in (L\*, C\*) at constant hue towards an anchor on the neutral axis.
Ottosson's adaptive-L0 rule picks the anchor from the pixel's position relative
to the hue's cusp (the point of maximum in-hull chroma):

```
L    = clip(L*, L*min, L*max)                  (a*, b* unchanged)
       if L ≠ L* and (L, a*, b*) is inside: done
C    = hypot(a*, b*)
h    = atan2(b*, a*)
Lc   = cusp(h)            linear between integer degrees, 359° wrapping to 0°
span = L*max − L*min
Ld   = L − Lc
k    = 2·(L*max − Lc)   if Ld > 0
       2·(Lc − L*min)   otherwise
e1   = k/2 + |Ld| + 0.05 · C · span / k
L0   = Lc + sgn(Ld) · (e1 − sqrt(e1² − 2·k·|Ld|)) / 2,   clipped to [L*min, L*max]
P(s) = (L0 + s·(L − L0),  s·a*,  s·b*),   s in [0, 1]
```

This is the normalised rule (L′ = (L − L\*min)/span, C′ = C/span, α = 0.05)
rewritten in L\* units. In L\* units only the α·C′/k′ term gains a factor of
span. When the pixel's chroma is small compared with its lightness distance
from the cusp, the anchor stays at the pixel's own (clamped) lightness. The
move then reduces chroma at constant L\*. As chroma grows, the anchor moves
towards the cusp's lightness, so far out-of-gamut, saturated colours keep
chroma at the cost of lightness. α sets how quickly that happens. Scaling a\* and
b\* by s moves along the line at constant hue without any trigonometry.

α is 0.05, close to lightness-preserving, because higher values grey or darken
pale out-of-hull colours, such as near-white backgrounds and skies, for a small
gain in yellow chroma.

The move bisects s in Q16 for 16 steps and keeps the inside end. P(1) is
outside, and P(0) = (L0, 0, 0) is a point of the hull's neutral interval. The
result is the last inside point found, or P(0) if there is none. The hull is
convex in XYZ but not in CIELAB. The bisection therefore finds a boundary
crossing of the line, not always the outermost one. The kept point is always
inside. Each probe is a CIELAB-to-XYZ conversion and an in-gamut test against
the hull. Two shortcuts save work without changing the result. A probe whose Q8
CIELAB value equals that of a bracket end reuses that end's verdict. The face
that rejected the previous probe is tested first.

The cusp table stores, for each integer hue, the L\* of the maximum in-hull
chroma (see [Colour panels from inks](#colour-panels-from-inks)).
`lab_to_xyz` clamps L\* to ±256 and a\*, b\* to ±512 only so the products
fit int32. No meaningful colour reaches those bounds. Every cusp of a colour
panel is at least 0.5 L\* inside the neutral interval. This keeps k above zero,
and keeps the anchor's arithmetic within int64 for any a\* and b\* the pipeline
can produce. The move therefore has no guard for a table that breaks this rule.

### S6: target

The in-hull XYZ is converted to linear sRGB with the inverse of the sRGB
matrix (`xyz_to_lin`), in Q16, without clamping. This target t is in the
same space as the inks' linear sRGB, so the ditherer can mix inks to it.

### Presets

A preset is a named `epi_intent_t`. `presets[0]` is the default, which is used
when the converter is given no intent. The EL133UF1 has these presets:

| preset | tone | detail | adapt | vibrance | veil | lift |
|---|---|---|---|---|---|---|
| Default | 0.5 | 0.75 | 0.5 | 1 | 0 | 8 |
| Soft | 0 | 0.75 | 0.5 | 1 | 0 | 8 |
| Deep | 1 | 0.75 | 0.5 | 1 | 0 | 8 |
| Bright | 0.5 | 0.75 | 0.5 | 1 | 0 | 16 |

Soft keeps the image's tonal proportions (pure black-point compensation),
which lifts shadows. Deep keeps midtones at their source lightness and
compresses the shadows. Default is halfway between them. Grey panels have
Default, Soft and Deep with the same values but lift 0 (adapt and vibrance have
no effect on grey).

Paper white is far darker than an LCD's white, so unlifted lower midtones look
dark beside the original. Every colour preset therefore uses lift. Otherwise
the presets without it would look darker than a lifted Default. The strength is
lift 8. At 4, dark images look dull. At 12, dark skin is over-lifted, fur washes
out and night scenes lose detail. Bright doubles the lift for low-key images
that still look dark at 8. It is not the default, because at 16 night scenes
lose detail and become grainy, and above 16 light images wash out.

Tone has the largest effect of any knob. Tone 1 loses detail in dark images, and
`detail` cannot recover it. The blur restores texture finer than σ, not the
separation of large dark areas. Default therefore uses tone 0.5. Detail masks
grain, but detail 1 over-processes skin at tone 1, so the presets use 0.75. Tone
is not derived from the image because a streaming converter has no whole-image
pass.

## Error diffusion

S7 (`src/epi_dither.c`) converts each row of targets into ink indices by error
diffusion. Each pixel gets the ink nearest to its target plus the error
diffused onto it. The remaining error is spread onto unprocessed neighbours.
Matching is done in ink-relative OKLab, where distance follows perceived
difference. The error is kept in linear sRGB, where the eye averages the inks'
light.

On Spectra 6 inks, linear-RGB matching builds a mid grey from white and the
colour inks with no black. CIELAB matching is grainier than OKLab. Serpentine
scanning reduces the worst grain. Jitter or Ostromoukhov and Zhou–Fang
coefficients add grain.

### Per pixel

For each pixel, with target t (Q16 linear sRGB):

```
(L_ok, a_ok, b_ok) = OK(t)
wc = min(1, hypot(a_ok, b_ok) / 0.04)
kl = 0.05 · (1 − ss(L_ok, 0.90, 0.97))
kc = 0.05 · wc

v  = t + err[x]                                   working value
i  = argmin_j |OK(v) − OK(ink_j)|²                ties → lowest j
e  = v − ink_lin[i]
lum = (e · n̂) · n̂
e′ = e − kl · lum − kc · (e − lum)
```

The nearest ink is the minimum squared Euclidean distance in OKLab between
the working value and each ink's precomputed OKLab. The working value and
the error are never clamped. A v outside [0, 1] is defined because the cube
root is signed.

### Damping

The error is damped before it is diffused. It is split into a luminance
part lum, its projection onto n̂ (the white ink's direction in linear sRGB,
i.e. the paper's neutral axis), and a chroma part e − lum:

- the luminance part loses kl = 5%, fading to 0 as the target's OKLab L
  rises from 0.90 to 0.97, so near-white areas keep their full luminance
  error and their mean tone;
- the chroma part loses kc = 5% for chromatic targets, scaled down linearly
  below OKLab chroma 0.04 to nothing for neutral targets, so neutral areas
  stay neutral on average.

Damping accepts a small bias in exchange for a shorter error memory. Error that
the inks cannot cancel nearby decays, instead of travelling far and smearing
into neighbouring regions. The coefficients are computed from the target t, not
the working value, so they are a property of the image, not of the dither
pattern.

Damping chroma on near-neutral targets pulls greys towards the ink that
dominates the mix (green on the EL133UF1). Damping luminance alone makes dark
colours grainy. Damping luminance up to white creates a hard edge where the
dots stop. At a 10% loss, separate saturated reds collapse onto one ink.

Most of damping's smoothness comes from dots that it no longer places. The loss
caps the accumulated error, so a colour close to an ink may never receive the
minority ink. Such a colour is in a **dead zone**. Grain falls far more where
dots are lost than where they are kept. Keeping those dots would lose the
smoothness, so the library accepts dead zones.

### Floyd–Steinberg, serpentine

Each component of e′ is split with the Floyd–Steinberg weights. Each part is
rounded to nearest, ties up, and the fourth tap gets the exact remainder, so the
parts sum to e′:

```
ahead         round(7·e′ / 16)
behind-below  round(3·e′ / 16)
below         round(5·e′ / 16)
ahead-below   e′ − (the other three)
```

Rows alternate direction. Row 0 and every even row run left to right. Odd rows
run right to left, with the kernel mirrored. Serpentine scanning avoids the
diagonal drift of a fixed scan direction.

The error memory is one row of (W + 2) Q16 triples plus a carry. Each cell
stores error for the current row ahead of the scan, and for the row below
behind it. For the
pixel at x with direction d, once E[x] has been read:

```
E[x + d] += ahead
E[x − d] += behind-below
E[x]      = carry + below
carry     = ahead-below
```

The carry starts each row at zero. There is one pixel of padding on either
side. Taps that fall outside the image are added to the padding. The padding is
never read as a pixel, and it is zeroed at the end of each row. The row's last
carry is discarded. Error pushed past an edge is therefore dropped without
branches.

### Exactness of the fast paths

Two shortcuts compute the same values as the plain formulas. The nearest-ink
search sums the squared differences in uint64 one component at a time. It stops
checking an ink as soon as the partial sum reaches the best distance so far.
This is valid when every component is below 2^30 in magnitude, which is checked
per panel at init and per pixel. Also, wc saturates without a square root when
a_ok² + b_ok² is large enough that the rounded chroma is at least 0.04
(2622 LSB in Q16).

## Grey panels

A grey panel has N levels (2 to 16), listed darkest first, whose measured
colours are neutral. The pipeline is the colour pipeline reduced to
lightness: the same S1 lightness, S2 blur and S3 tone code, no adaptation,
vibrance or hull, a target in Y, and a one-channel S7.

### Levels from measurements

Each level's luminance is the CIE Y of its measured sRGB8, computed exactly
in integers from the constant tables (Q16 EOTF × Q16 matrix row = Q32), and
expressed relative to the lightest level with one rounding:

```
Y_i       = Σ_c M_srgb[1][c] · lin(m_i,c)                 Q32, exact
level_y_i = (Y_i · 2^16 + Y_last / 2) div Y_last          Q16
```

so the lightest level is exactly 1 (65536). "White" below means the lightest
level, and b = level_y_0 is the darkest.

Converting colour to grey this way uses luminance. A lightness computed in the
gamma-encoded domain, such as HSL's (max + min)/2, maps pure blue and pure
yellow to the same grey, although their luminances differ by more than a
factor of ten. Y keeps them apart.

**Why levels depend on the waveform.** An intermediate grey on e-paper is a
partial transition of the particles, and the waveform sets it. The waveform is
the drive pulses' sequence and length, the frame rate, the source voltage and
the lookup table (LUT) that the controller or driver loads. The same code on
the same glass produces a different reflectance under another waveform, and the
end levels can differ too. A grey calibration therefore describes a glass driven
by one specific waveform. The shipped GDEY075T7 calibrations record their
waveform. Another frame rate, voltage, LUT or driver needs its own measurement.

### S1 to S6 on grey

- **S1:** L\*src from source Y, by the colour code. There is no chromatic
  adaptation: a white-point tint has no meaning on grey output. The
  converter keeps L\*src (int16) from the push instead of the sRGB8 row, so
  S1 runs once per pixel.
- **S2:** the same blur.
- **S3:** tone and detail as for colour, with T0 built with W_y = 1 and
  B_y = b, and the midtone curve's L\*min = L\*(b) rounded to Q8. The moving
  knee of the midtone curve applies to a light black on low-contrast glass.
- **S4:** the veil applies. Vibrance and adapt are ignored.
- **S5:** L\* is clamped to [L\*min, 100].
- **S6:** the target is the Y of that L\* relative to white:
  t = f⁻¹((L\* + 16)/116), with a rounded division by 29 in Q24, f⁻¹ in Q24,
  and one rounding to Q16. L\* 100 gives exactly 65536, so source white maps to
  the lightest level with zero error.

### S7 on grey: coverage toe

Error diffusion between two levels renders a target just above a level as
sparse, isolated dots of the next level. In mono, for example, lifted shadows
become dark areas speckled with single white dots. The **coverage toe** removes
the sparsest coverage at both ends of every gap between levels. In the gap
y_g ≤ t < y_{g+1} the target's coverage c (its position in the gap) is remapped
and turned back into a target:

```
gap = y_{g+1} − y_g
c   = ((t − y_g) · 2^16 + ⌊gap/2⌋) div gap                 Q16, rounded
c′  = toe(c)                for c < 1/2
      1 − toe(1 − c)        for c ≥ 1/2
t′  = y_g + round(c′ · gap)

toe(c) = 0                                                 c < d
         c0·(3s² − 2s³) + (c0 − d)·(s³ − s²),             d ≤ c < c0
             s = (c − d) / (c0 − d)
         c                                                 c ≥ c0

d  = 0.03   (1966 in Q16)
c0 = 0.11   (7209 in Q16)
```

toe is 0 below d and the identity from c0. In between it is the cubic Hermite
from (d, 0) with slope 0 to (c0, c0) with slope 1. It is therefore continuous,
with a continuous slope, and monotone. Coverage below 3% snaps to the level.
Coverage from 11% to 89% is unchanged. Targets outside [y_0, y_last) are
unchanged. The gap is found by binary search on `level_y`. s is rounded to Q16,
and h is computed exactly in int64 and rounded once.

These values balance sparse dots against shadow tone. With no toe, dark areas
are grainy with isolated dots. A toe twice as wide darkens them noticeably.
Where a gap is narrow in lightness, as at the top of the GDEY075T7's 4-grey
mode, the toe spans little L\* and barely changes near-white grain. Zhou–Fang
coefficients and threshold modulation do not improve on the toe, and need extra
tables and a hash.

Rounding c (not flooring it) makes t′ = t exactly wherever c′ = c. Init
therefore stores each gap's identity band (c in [c0, 1 − c0], 78% of the gap)
as two bounds on t in the ditherer's context. Pixels in the band skip the
division and the cubic. The bounds are exact. The band is computed in integers
from the same rounding, and a test checks the fast path against the full
formula for every t.

Everything after the toe uses t′:

```
kl = 0.05 · (1 − ss(cbrt(t′), 0.90, 0.97))
v  = t′ + err[x]
i  = first level with v ≤ thr_i, else the lightest
e  = v − level_y_i
e′ = e − kl · e
```

The nearest level is chosen in cbrt(Y), which is OKLab L for a neutral, with
ties to the darker level. No per-pixel cube root is needed. Init builds the
thresholds

```
thr_i = ⌊((cbrt(y_i) + cbrt(y_{i+1})) / 2)³ · 2^16⌋,   clamped to [y_i, y_{i+1} − 1]
```

cbrt is monotone, and the floor makes the test exact for integer v. Comparing v
with these thresholds therefore gives the same choice as comparing cube roots.
A v below 0 or above 1 maps to the darkest or lightest level with no special
case. All grey error is luminance, so damping has only the luminance term. The
cube root in kl is skipped where t′ ≤ 47185 (0.72) or t′ ≥ 60294 (0.92). There
the smoothstep is exactly 0 or 1. The error is
then split and diffused exactly as for colour (same split, serpentine
order and dropped edge error), in one channel.

### epi_grey_panel_init

`epi_grey_panel_init` builds a grey panel at runtime from measured levels. It
uses caller storage of `epi_grey_panel_size` bytes, which is 447 B on a 64-bit
host. The storage can have any alignment, because the size includes the
alignment slack. The storage contains the `epi_panel_t`, its tables and a copy
of the levels. The panel stores only a pointer to the name.

Init validates the config. It requires a non-NULL name and levels, sizes ≥ 1,
2 to 16 levels, σ in (0, 10.5] (so r = ⌈3σ⌉ ≤ 32), a lightest level with Y > 0,
`level_y` strictly increasing in Q16, and a darkest level for which the midtone
curve has a monotone knee (L\*min below 66.29). Init does not check codes.
`epi_pack_row` checks that they fit its format. A rejection returns
`EPI_ERR_INVALID_ARG` with a short English reason, for logs and people.

It then derives `level_y`, the thresholds and the Gaussian kernel. The
kernel uses the library's own `epi_exp_d` and the same operations, in the
same order, as panelgen's kernel rule. It reproduces panelgen's taps for
every σ = k/100 in (0, 10.5]. Init uses only deterministic arithmetic, so the
same config produces the same panel, bit for bit, on every target. Every grey
panel, runtime or generated, shares one set of presets, `epi_grey_presets`:
the Default, Soft and Deep of [Presets](#presets).

## Colour panels from inks

`epi_colour_panel_init` builds a colour panel at runtime from measured inks, in
caller storage of `epi_colour_panel_size` bytes (any alignment; the size includes
the slack), which is 2,735 B on a 64-bit host. The storage holds the
`epi_panel_t`, its tables and a copy of the inks; the name and a cast field's
offsets are kept by pointer.
The panel's presets are `epi_colour_presets`: the four of [Presets](#presets),
EL133UF1's values, shared by every runtime colour panel.

The derivation is in `src/epi_colour_panel.c`. It uses double, under the rules
of [Init-time floating point](#init-time-floating-point). `tools/panelgen` runs
the same code for a built-in panel ([Panel tables](#panel-tables)). Quantisation
is q(x, n) = sign(x)·⌊|x|·2^n + 0.5⌋ throughout.

- **Inks.** The EOTF converts each measured sRGB8 value to linear sRGB, and the
  4-decimal matrix converts that to XYZ. x^2.4 is computed as x²·(x²)^(1/5). The
  fifth root uses Newton's method from 1, which falls monotonically until
  rounding stops it. W and B are the first inks with the largest and smallest Y.
- **Hull.** A face is a triple of inks whose plane has all the inks on one side.
  Triples are enumerated in lexicographic order. Each face is oriented so that
  the inside is n·x + d ≤ 0, with n a unit vector. A point within 1e-11 of a
  plane counts as on it. Faces within 1e-9 of each other merge, so that coplanar
  inks make one face. For example, a cube of 8 inks has 6 faces. This order is
  the face order of the tables. Normals are rounded to Q16 and offsets to Q32.
  Each offset is then lowered until every ink, in Q16, tests inside in exact
  integer arithmetic. Without this an ink could test outside its own hull and
  be moved by S5.
- **Matrices.** The Bradford matrix A (D65 to W/W_y), the black-point scale k,
  `lin_to_panel_adapt` = diag(k)·A·M_srgb with its rows adjusted so each sums
  exactly to W − B in Q16, `lin_to_panel_bpc` = (W_y − B_y)·M_srgb,
  `xyz_to_lin` = M_srgb⁻¹, `lin_to_lms` = M1·diag(1/w) and `lms_to_oklab` = M2.
  The two constant inverses are computed by the adjugate.
- **Inks and n̂.** Each ink's linear sRGB, computed directly rather than from
  XYZ so that a zero channel stays exactly zero, and its ink-relative OKLab (the
  white ink is exactly (1, 0, 0)), and n̂ = w/|w|.
- **Neutral interval.** The segment of the ray Y·W/W_y inside the hull, shrunk by
  1e-9 in Y so that the end points test inside. Because the black ink need not be
  exactly neutral relative to the white ink, L\*min can be slightly above the
  black ink's L\*. A face through the origin and W contains the ray in its plane.
  A neutral black and white can make such a face. For it, k and d in
  k·Y + d ≤ 0 are both rounding noise. A face with |k| at most 1e-11 therefore
  sets no bound.
- **Cusp table.** For each integer hue 0..359, the L\* of maximum in-hull chroma.
  If there are several maxima, the first is used. The in-hull chroma at a given
  (L\*, h) is found from a probe at chroma 200, bisected at constant L\* and hue
  for 20 steps with a containment tolerance of 1e-7 in XYZ. The search samples
  64 L\* values over the neutral interval. It then runs 4 refinement passes of 17
  samples spanning the best sample's neighbours. Each pass narrows the step by a
  factor of 8 (from about 1 L\* to about 2.5·10^-4). The hull is convex in XYZ
  but not in CIELAB. Near a cusp a ray can therefore leave the hull and come
  back, and the result depends on which midpoints the bisection tests. A
  bisection therefore tests every midpoint. It stops early only once its upper
  end falls to the value it has to beat. That is the value of a sample already
  known, the previous pass's best or the sample that won the previous hue's first
  pass. In-gamut tests in double are the slow part: about 400,000 for most inks.
  They are slowest on a target with no double-precision FPU. The inner loop
  therefore also tests first the face that rejected the last point, as S5 does,
  and evaluates Y once per L\*.
- **Kernel.** The Q15 Gaussian of [S2](#s2-base) for the panel's σ, from
  `epi_gaussian_kernel_q15`, shared with grey panels.
- **Neutral cast.** The config's knots, interpolated linearly at each integer L\*
  and zero outside the first and last, rounded to Q8 ([Neutral cast](#neutral-cast)).
  Init checks the knots with the rest of the config's structure, so
  `epi_colour_panel_size` checks them too. There must be at most 16, with L\*
  strictly ascending in [0, 100], and a\* and b\* in [−30, 30].
- **Cast field.** The config's grid, copied, and its offsets by reference
  ([Cast field](#cast-field)). Init checks it with the knots: 2 to 32 nodes on each
  axis, the first L\* node in [0, 95], and every offset in [−30, 30].

The optional progress callback of `epi_colour_panel_config_t` is called after each
hue of the cusp search and sees no tables, so it can't affect the panel's determinism;
if it returns false, init returns `EPI_ERR_CANCELLED`.

If the inks can't make a panel, init returns `EPI_ERR_INVALID_ARG` with a
reason. `epi_colour_panel_init` passes the reason on from the internal
`epi_colour_tables_derive`. The
conditions, in order, keep the double arithmetic in its domains and the converter's
integer arithmetic in range:

- The inks span three dimensions and at most 32 faces.
- W's nominal Y is the largest of the inks' nominal Y. Zero or equal nominals pass.
  W is the lightest measured ink, so a pale ink measured lighter than the real white
  would otherwise replace it, and source white would render in that ink.
- B's nominal Y is the smallest of the inks' nominal Y, for the same reason. A dark,
  near-neutral ink measured darker than the real black would replace it, and source
  black would render in that ink. The cusp margin rejects a strongly tinted one anyway.
- W's X, Y and Z are above 512 in Q16, so that W's reciprocal fits int32. B's Y is
  below W's in Q16.
- W has no zero channel: `lin_to_lms` divides by each.
- Every cone response relative to W is in the domain of `epi_cbrt_d`: 0, or in
  [2^-16, 2).
- The ray enters the hull, and L\*min is at least 0 and has a monotone midtone knee
  (`epi_midtone_monotone`).
- The probe is outside the hull: if a bisection never moves its upper end, the
  chroma search has no answer.
- Every cusp is at least 0.5 L\* inside the neutral interval. The margin is derived
  in `src/epi_panel_tables.h` from the cusp move's arithmetic ([S5](#s5-gamut-mapping)).
  The search exits at the first hue that fails. An interval under 1 L\* fails at the
  first hue.

Two ranges need no condition. L\*max can't pass 100, because W is on the ray and no
ink is above it in Y. Every entry of `lin_to_panel_adapt` fits Q16, because M_srgb
bounds X/Y and Z/Y for any inks (`src/epi_colour_panel.c`).

Four inks never pass. With white and black at two vertices of a tetrahedron, one
of two things happens. The axis can have inks on one side only, so the hues on
the other side have no chroma to peak. Or the black ink is one of the three
around the axis, so the hues towards it peak below L\*min. The config therefore
needs at least five inks: white, black and three colours around the axis.

Init allocates no memory. Its stack stores the doubles for 16 inks and 32 faces.
A build that only uses const panels doesn't link this file.

## Resampling

The resampler (`src/epi_resampler.c`) resizes 8-bit sRGB by separable
convolution, one axis at a time, in the gamma-encoded domain. It crops a
source rectangle (`src`, in float source pixels) and resizes it to a
dst_w × dst_h rectangle. It pastes the result at (`dst_x`, `dst_y`) on a
dst_width × dst_height canvas of a background colour. The placement may
overhang or miss the canvas, and only its visible part is computed. The
coefficient computation is derived from Pillow's resampling code (see
`LICENSE`).

### Filters

| filter | kernel | support (source pixels) |
|---|---|---|
| BOX | 1 on (−0.5, 0.5] | 0.5 |
| BILINEAR | 1 − \|x\| | 1 |
| BICUBIC | Keys cubic, a = −0.5 | 2 |
| LANCZOS3 | sinc(x) · sinc(x/3) | 3 |

The bicubic is evaluated as ((a + 2)·x − (a + 3))·x·x + 1 for |x| < 1 and
(((x − 5)·x + 8)·x − 4)·a for |x| < 2. Lanczos uses the library's own sine
(`epi_sin_d`, fdlibm's medium-range argument reduction and kernel
polynomials), not libm.

### Coefficients

For one axis with source extent [x0, x1) and output size n:

```
scale   = (double)(float)(x1 − x0) / n
fs      = max(1, scale)
support = filter support · fs
centre_i = x0 + (i + 0.5) · scale
window_i = [trunc(centre_i − support + 0.5), trunc(centre_i + support + 0.5)),
           clamped to [0, source size)
w_ij    = filter((j − centre_i + 0.5) / fs),   j in window_i
k_ij    = round(w_ij / Σ_j w_ij · 2^22)        half away from zero
```

The extent is computed in float first, as the config stores it. When
shrinking, the support widens by the reduction factor, so the filter
low-passes at the output's sampling rate. Weights are normalised by their
sum in double and then rounded individually to 22-bit fixed point. They are
not renormalised after rounding. Every expression is evaluated as written,
without fused multiply-adds. For BOX on an integer rectangle, the last bit
of a centre can decide whether an edge pixel is in the window.

Horizontal coefficients are computed at init and stored per visible output
column (window start and length, and the weights packed end to end). Vertical
coefficients are computed per output row as it is produced, since only one
row's worth is needed at a time.

### Passes and clamping

Each pass accumulates in int32 per channel, starting from 2^21 (so the shift
rounds half up), and the result is

```
out = clamp(sum >> 22, 0, 255)          (a negative sum gives 0)
```

The first pass is clamped to 8 bits before the second pass reads it, which
bounds the ringing of BICUBIC and LANCZOS3 to the 8-bit range between the
passes as well as at the output. Sums stay below 1.4·2^30 for every filter.

### Pass order and copies

Normally the horizontal pass runs first, as each source row is pushed, and
only on the rows the vertical pass will read. The vertical pass runs as each
output row is popped. For very tall sources, when
src_height > 100·src_width and the placement height dst_h is smaller than
src_height, the vertical pass runs first and the horizontal pass second. Each
pass keeps its own copy rule below, with the 8-bit clamp between them. The
ring buffer then stores source rows rather than resampled ones. If either axis
on this path is a copy, the order makes no difference and the normal order is
used.

An axis is copied instead of convolved when it is the identity: the output
size equals the source size and the rectangle spans the whole axis from 0.
Both axes are copied when the rectangle is an integer crop of exactly the
output size (integer src.x and src.y, with src.w = dst_w and
src.h = dst_h). A crop of exactly the output size along one axis only still
convolves.

### Layout helpers

`epi_layout_cover` and `epi_layout_fit` fill the rectangles for the two
common layouts, in float. Each lays out a region of the source, such as the
framing a user chose. The region is an `epi_rect_t` in source pixels, and NULL
means the whole source. A layout works on the region's extents, region.w and
region.h, and adds its origin to the source position. A whole-source region
therefore produces exactly the same result as NULL.

**Cover** fills the output and centre-crops. It uses
scale = max(dst_width/region.w, dst_height/region.h). The axis that sets the
scale uses the whole region extent. The other axis uses dst/scale (at most the
region extent), centred within the region at start + (extent − size)/2. The
placement is the whole output.

**Fit** fits inside the output on the background. It uses
scale = min(dst_width/region.w, dst_height/region.h). The rectangle is the
region. dst_w = round(region.w·scale) (half away from zero, kept in
[1, dst_width]), and dst_h likewise. The placement is centred at
⌊(dst_width − dst_w)/2⌋ and ⌊(dst_height − dst_h)/2⌋.

The region follows the same rule as the resampler's source rectangle. So must
the result, because the layout's output is meant to go straight to init.
Two cases need care. A tiny region makes the fit scale huge or infinite. An
extent at or over the output size is therefore set to the output size without
converting it to an integer. A tiny region can also make the cover crop extent
underflow, so the extent is kept at the smallest normal float (at most the
region extent). A layout whose result would break the rule returns
`EPI_ERR_INVALID_ARG` and leaves the config unchanged.

## Fixed-point arithmetic and determinism

The output is a pure function of the input rows and the configuration, and
it is byte-identical on every supported target: host (x86-64 and ARM),
ESP32 (Xtensa and RISC-V) and WASM. A preview computed in a browser therefore
uses exactly the ink codes the device will get. This depends on three rules.
The per-pixel code is integer-only. The init-time floating point uses only
correctly rounded IEEE operations. The one implementation-defined behaviour the
code relies on, arithmetic right shifts of negative values, is checked at compile
time.

### Number formats

Qn means n fractional bits. Every conversion from a wider value rounds to
nearest. Ties go up in `epi_round_shift`, and away from zero in a rounded division
by a constant.

| quantity | format |
|---|---|
| linear light, XYZ, matrices | Q16 in int32; products Q32 in int64 |
| L\*, a\*, b\* | Q8 in int32 (int16 for L\*src, base and blur rows) |
| CIELAB ratio X/Xn | Q25 forward, Q24 inverse |
| CIELAB f(t) | Q19 forward, Q24 inverse |
| D, gains, smoothstep results | Q16 |
| tone table T / gain table g | Q8 / Q16, 401 knots at 1/4 L\* |
| cusp move L\*, C\*, anchor | Q16 L\* units; s in Q16 |
| cusp table | Q8 in uint16 |
| cast field offsets / cell fractions | Q8 in int16 / Q16 |
| hull normals / offsets | Q16 / Q32 |
| OKLab, diffused error, working value | Q16 in int32 |
| damping coefficients | Q24 |
| grey level_y, thresholds, targets | Q16 |
| detail kernel | Q15, taps summing to exactly 2^15 |
| resampler weights | Q22 in int32 |

Q16 for OKLab and the error gives 16 fractional bits with headroom for
working values well outside [0, 1].

### The integer hot path

Everything that runs per pixel is integer code. Products are computed in int64
and narrowed once, by `epi_round_shift`: add half, then an arithmetic right shift.
A colour pixel rounds over a hundred times, so this has no branch on the sign.
The nonlinear functions are
integer primitives. They are inline in `src/epi_math.h`, because under an
interpreted WebAssembly runtime a call costs about as much as a small body:

- **Cube root** (CIELAB f, OKLab), Q16 in and out, signed. The input is
  normalised to 2^(3q)·u with u in [1, 8), so cbrt = 2^q·cbrt(u), and
  cbrt(u) is linearly interpolated in a 385-knot Q30 table (128 intervals
  per octave of u) and rounded once. Error is at most max(1 LSB, 2^-16
  relative). The function is odd and monotone by construction.
- **Cube** (CIELAB f⁻¹): multiplications.
- **Square root** (hypot, the cusp anchor, the cast field's fade): exact
  integer square root by Newton's method from a table seed above the root,
  corrected to the floor root, then rounded to nearest where needed. A 64-bit
  input needs one 64-bit division, which is a library call on a 32-bit target.
- **atan2** (hue, for vibrance and the cusp move): octant reduction, a Q16
  ratio and a 129-knot table of atan in degrees, result in Q8 degrees,
  within 0.01°.
- **smoothstep**: the polynomial in Q30, rounded once to Q16. It is exactly 0
  and 1 outside the ramp.

Divisions are by init-time reciprocals (the white ink ratios) or by
constants (the CIELAB inverse, which uses exact rational constants such as
(L + 16)/116 = (L·2^8 + 4096)·2^14/29 in Q24).

Repeated colours reuse work, since each stage is a function of its inputs
alone. A pixel whose source colour and base equal its left neighbour's reuses
the neighbour's target. Photos also repeat a few colours often without their
being neighbours, so a row keeps two caches, each direct-mapped by a
multiplicative hash of its key. S1 depends only on the source colour, so the
first stores S1's results (L\*src, the chroma share and the lifted CIELAB) for
64 colours, keyed by the sRGB8 colour. Past S4 the target depends only on S4's
colour, so the second holds 16 such colours and their targets. Both are
cleared at the start of each row, so a row's work depends on that row alone.
They are about 2 KB together, so they are stored in the converter's workspace
rather than on the stack, which is small on ESP32 tasks. The dither reuses its
damping coefficients when the target repeats. Flat areas and colours clipped
to the gamut repeat most.

### Init-time floating point

The tables that depend on the intent or on a runtime panel are built in
double at init: the tone and gain tables, the colour tables of
[Colour panels from inks](#colour-panels-from-inks), the grey thresholds and
L\*min, the Gaussian kernel and the resampler's horizontal coefficients. The
resampler's vertical coefficients are computed the same way, once per output
row as it is popped. This code uses
only + − × ÷, integer arithmetic and exact bit manipulation, which IEEE 754
rounds identically on every conforming target. The transcendental
functions it needs are the library's own, never libm's:

- `epi_cbrt_d`, for +0 and 2^-16 ≤ x < 2 (level Y, the CIELAB ratio and a colour
  ink's cone responses): exact exponent decomposition, six Newton steps and one
  correction step whose residual is computed exactly (Dekker two-product),
  correctly rounded except possibly in near-halfway cases;
- `epi_sqrt_d`, for +0 and positive normal x (a hull face's normal and n̂): the same
  shape with four Newton steps, within 1 ulp;
- `epi_exp_d`, for finite x ≤ 0 (the Gaussian kernel's −i²/2σ², which reaches
  −0 at the centre tap and passes the −746 underflow to +0 for σ below about
  0.026): Cody–Waite reduction by ln 2 and a degree-13 Taylor polynomial,
  within 1 ulp where the result is normal;
- `epi_sin_d` (resampler, and the colour panels' hue directions, with
  cos(r) = sin(r + π/2)): fdlibm's medium-range reduction and kernels,
  within 1 ulp.

Two build conditions complete this. First, contraction of a·b + c into a fused
multiply-add rounds differently, so the library builds with
`-ffp-contract=off` (MSVC: `/fp:precise`), in CMake and in the ESP-IDF
component alike. Second, double expressions are evaluated in double
(FLT_EVAL_METHOD 0). This is true for x86-64 SSE, ARM, Xtensa soft-float and
WASM, but not for 32-bit x87. Float inputs (the intent knobs, σ, the
resampler's rectangle) widen to double exactly.

`src/epi_fp.h` is included first by every source file that does floating
point. It enforces both conditions at compile time. A build with excess
precision (`FLT_EVAL_METHOD` other than 0, or 16 on targets with native
`_Float16`) or with fused contraction fails to compile, instead of drifting
silently. Clang and MSVC get the contraction pragma. GCC cannot accept it
without a warning, so for GCC the header instead rejects a target with
`__FP_FAST_FMA` unless `EPI_FP_CONTRACT_OFF` is defined. ISO modes such as
`-std=c11` do not contract and need nothing. Anyone compiling the sources
outside CMake must pass `-ffp-contract=off` and `-DEPI_FP_CONTRACT_OFF` (GCC
and Clang) or `/fp:precise` (MSVC), and must not use `-ffast-math` or an
x87 floating-point mode.

Generated panel tables are stored as integers, so they are identical everywhere
by construction. Runtime tables are identical because of these rules.

### Regression hashes

The host test suite checks the output against stored hashes. The converter
tests hash (FNV-1a 64) the ink codes of four synthetic 157×119 images
(gradient, hue ramp, noise, a neutral page) under each EL133UF1 preset. The
grey tests do the same for three images on a 4-level and a 2-level test panel
under each grey preset. The resampler tests hash the output of each regression
case. Further fingerprints cover the maths primitives (the double ones over
their stated domains), the intent context and the tables of three runtime
colour panels. CI runs the suite on a host matrix (Linux with GCC and Clang,
macOS, Windows with MSVC) and under Node in an Emscripten build. The ESP-IDF
test app (`tests/esp_idf`) runs the same suite on ESP32 targets (Xtensa and
RISC-V, under QEMU). A change that alters any byte of output on any of these
targets therefore fails. A hash is updated only for an intentional change to
the output. The failing test prints the new values.

## Panel tables

`tools/panelgen` writes the constant tables as C: `src/epi_srgb.c` (the
panel-independent Q16 EOTF table and sRGB matrix), one `src/panels/<panel>.c` per
colour panel, and on request a grey glass's calibrations. `palette.py` stores the
ink tables and `panels.py` the panel definitions. `gen.py` and `grey.py` render C.

### Built-in colour panels

A built-in colour panel's tables are computed by the library's own derivation
([Colour panels from inks](#colour-panels-from-inks)). panelgen compiles
`tools/panelgen/colour_tables.c` with `src/epi_colour_panel.c` and the sources it
links, using the library's floating-point flags. That program runs
`epi_colour_panel_init` on the panel's size, inks, codes and σ. It also uses the
knots of the panel's neutral-cast JSON if `panels.py` names one (`neutral`), and
the grid of its cast-field JSON if it names one (`cast_field`). It prints the
tables and the ID. The
EL133UF1's are `tools/panelgen/measurements/el133uf1-neutral-2026-11-05.json`,
`{"panel", "source", "knots": [[L*, a*, b*], ...]}`, and
`tools/panelgen/measurements/el133uf1-cast-field-2026-11-27.json`,
`{"panel", "source", "origin": [L*, a*, b*], "counts": [L*, a*, b*], "offsets": [[a*, b*], ...]}`
with the offsets in Q8. `gen.py` renders the integers
the program prints, the field's offsets as a const array the tables point at,
beside the panel's own presets. Generating
a colour panel therefore needs a C compiler, and gives the panel
`epi_colour_panel_init` builds from the same inputs: `test_colour_panel_el133uf1`
requires every table field and the ID to match, on every target the suite runs on.

If the derivation refuses the inks, σ, knots or cast field, or `epi_intent_init`
would refuse the presets, generation fails with the reason and nothing is
written.

### Inputs SHA-256 and the check mode

Each generated file starts with the command that produced it and an
**Inputs SHA-256**: the SHA-256 of a canonical JSON (sorted keys, compact)
of the generator's inputs. For a colour panel that is the panel definition, the
ink table, the neutral-cast and cast-field JSON (parsed, so line endings don't
change them) and a format version.
For a grey glass it is the glass definition, the SHA-256 of the levels JSON's
bytes, the sRGB inputs and the grey rules. A changed hash in a diff therefore shows
that an input changed, not just the output.

Generation is deterministic. `python -m panelgen --check` therefore regenerates
in memory and compares byte for byte with the committed files. It exits with
status 1 and names any stale file. It writes nothing. The pytest suite also
regenerates twice into temporary trees and compares. A colour panel's tables
are the same on every platform, because the C determines them
([Init-time floating point](#init-time-floating-point)). Only a grey panel's
header can differ on Windows (tools/panelgen/README.md).

### Grey calibrations

A grey glass can ship as const calibrations, so firmware need not call
`epi_grey_panel_init`. `python -m panelgen <glass> --levels LEVELS.json`
writes `src/panels/<glass>.c` with one `epi_panel_<glass>_<mode>` per mode
(for the GDEY075T7, `_mono` and `_grey4`). The levels JSON has one entry per
mode with the measured sRGB8 (`perceived`, darkest first), `nominal` and
`codes`. It also has a `photocal` block with a date and a waveform. The
generator requires both and records them in the file header, because the
levels are only valid for that waveform. A JSON marked as a placeholder is
refused unless `--allow-placeholder` is given, and the result is then labelled
as such.

`grey.py` computes the tables by `epi_grey_panel_init`'s rules. It computes
`level_y` in exact integers from the same Q16 sRGB tables. It computes the
thresholds and kernel with line-by-line transcriptions of `epi_cbrt_d` and
`epi_exp_d`, in the C's order of double operations (Python floats are IEEE
doubles and CPython does not fuse operations). It computes the ID with
`hashlib` and `struct`. The test gate compiles each generated file with the
library. It requires every table field, the levels, the ID and the converter
output to equal what `epi_grey_panel_init` builds at runtime from the same
levels. `test_grey_panel_builtin` checks the shipped panels on every target.
Generated grey panels define no presets of their own. They reference
`epi_grey_presets`, which has its own file (`src/epi_grey_presets.c`) so that
linking a generated panel does not link `epi_grey_panel_init`.

### Panel ID

`epi_panel_t.id` is 16 bytes that identify the calibration inputs that can change
the bits sent to the panel. Firmware can use it to tell whether a stored frame
was rendered for the panel it has. A frame is current while the pair (library
version, ID) is unchanged. The ID does not cover the rendering algorithm:
`epi_version()` covers that. It also does not cover the mapping from preset
names to intents. A caller that stores frames by preset name must track that
mapping itself.

The ID is the first 16 bytes of the SHA-256 of a canonical serialisation. Every
integer in it is little-endian. The serialisation contains the ASCII tag
`epi-panel-id-v1`, the kind (1 grey, 2 colour), the width and height (u16 each),
the ink count (u8) and each ink's code and measured sRGB8 (u8 each), σ's
binary32 bits, and the neutral-cast knot count (u8, 0 for grey) and each knot's
L\*, a\* and b\* binary32 bits. −0 is written as +0, since init treats the two
alike. A panel with a cast field adds the field's first node (i8 each), its node
counts (u8 each) and every offset (i16). A panel without one adds nothing, so
its ID is the same as if the library had no such field.

The serialisation includes exactly the inputs that affect the panel bits. The
codes are what the panel is sent. The measured colours, knots and field
determine the tables, and σ determines the kernel. A frame is rendered at the
size. The names are not included, because they change nothing. The nominal
colours are not included either. They are used only by nominal previews and by
a colour init's checks of which inks are white and black. Those checks accept
or refuse inks but change no table. A grey calibration's waveform is
distinguished by its measured levels and codes. Two waveforms' calibrations of one glass
therefore share an ID only when those match. The bytes are opaque. Callers
compare them, and the serialisation is not a contract, so the tag can change
with it.

Init computes the ID after validation, from the values it keeps. panelgen writes
the same bytes into generated panels (the colour ones from the library's own
code). The hash code is in its own files (`src/epi_sha256.c`,
`src/epi_panel_id.c`). Only the two inits call it, so firmware that uses only
const panels does not link it. All zeros means unknown, as in a hand-built
`epi_panel_t`.

### Adding a panel

See [Adding a panel](adding-panels.md) for the steps and the limits on inks,
levels and sigma.

## Streaming and output

### Converter rows and lag

The converter consumes and produces rows top to bottom. The image height is
in the config, so the converter knows when the last row arrives. `push` does the work
that depends only on the incoming row: S1's L\*src and the horizontal blur
pass. `pop` does everything for one output row: the vertical blur pass,
S1 again (colour only, from the stored sRGB8 and, unless `low_memory`, the
stored L\*src) and S3–S7, then the map from ink indices to ink codes.

Output row y needs the source row y and the horizontally blurred rows
y − r .. y + r, clamped to [0, H − 1], so it is ready once input row
min(y + r, H − 1) has been pushed. Pushing the last row therefore makes all
remaining rows ready, using the replicated bottom edge. The rings are indexed
by row number. Input row i is stored in source (and L\*src) slot i mod (r + 1)
and in blur slot i mod (2r + 1). A push is accepted only while
pushed − popped ≤ r. This keeps every row that a pending output still needs in
every ring. After every push, the caller pops until `pop` stops returning
`EPI_OK`. A push that breaks this rule is a programming error. It asserts in
debug builds. Otherwise it is rejected (`push` returns `EPI_ERR_NOT_DRAINED`),
without touching memory.

The colour converter stores source rows as sRGB8 rather than S1's results.
This halves the source ring, but S1 (a matrix blend and three cube roots per
pixel) must be repeated at pop. L\*src is the exception. Push already computes
it for the blur, so the converter stores it in a ring of r + 1 rows
((r + 1)·W·2 bytes), and pop does not compute it again. `low_memory` in
`epi_config_t` removes that ring and computes L\*src again at pop with the same
code, so the output is unchanged. On colour panels it saves about a fifth of
the workspace and costs some speed. It is meant for devices where memory is the
tighter limit. The grey converter needs nothing from the source but L\*src, so
it stores that (int16) and runs S1 once, regardless of `low_memory`.

### Workspace

Everything is stored in the caller's workspace, in the blocks below, in this
order. Each block is rounded up to the alignment of `long long`, `long double`
and pointers. The size includes that alignment minus one byte of slack, so any
start address works:

| block | colour | grey |
|---|---|---|
| converter state, incl. intent and ditherer contexts | about 6.7 KB (mostly the tone tables) | same |
| error row | (W + 2)·3·4 B | (W + 2)·4 B |
| target row | W·3·4 B | W·4 B |
| blurred-L\* ring | (2r + 1)·W·2 B | same |
| scratch row (base at pop; L\*src at push with `low_memory`) | W·2 B | same |
| source ring | (r + 1)·W·3 B (sRGB8) | (r + 1)·W·2 B (L\*src) |
| L\*src ring, unless `low_memory` | (r + 1)·W·2 B | none |
| row caches | 1,984 B | none |

The size depends on the panel (through r and the kind), the width and
`low_memory`, not the height. On a host where that alignment is 8 bytes, the
EL133UF1 (r = 18) needs 320,903 B at W = 1600. Of that, the blurred-L\* ring
is 118,400 B, the source ring 91,200 B and the L\*src ring 60,800 B. At
W = 1200 it needs 242,903 B. With `low_memory` these two sizes are 260,103 B
and 197,303 B. The GDEY075T7 (r = 15) needs 90,103 B at W = 800. On ESP32 the
workspace is normally in PSRAM.

### Resampler streaming

The resampler keeps a ring buffer of rows, as many as the largest vertical
window. Each row stores the horizontally resampled visible columns (on the tall
path, the span of source columns the horizontal pass needs). A pushed source
row is processed only if some visible output row reads it. Rows outside the
rectangle's vertical window or below the visible placement are counted and
skipped. Output rows come out top to bottom. A background row above the
placement is ready at once, even before any push. A placement row is ready as
soon as the last source row of its window has been pushed. Rows below the
placement are ready right after the last placement row. The push contract is
the same as the converter's: after every push, pop until `pop` stops returning
`EPI_OK`.

The workspace stores the horizontal coefficients (each visible column's taps),
one row of vertical weights, the ring, a scratch array of doubles (one per
tap of the larger window) in which each filter tap is evaluated once, and on
the tall path one row of vertical results. For a 4000×3000 source
cover-fitted to 1200×1600 it is 21,295 B with BOX and 102,495 B with
LANCZOS3. It grows with the source dimensions, because shrinking widens the
windows. For example, a 65535×65535 source needs 2,075,223 B with LANCZOS3. The
resampler rejects a source with a side over 65535 or an area over
`max_src_pixels` (default 100 megapixels), with `EPI_ERR_SOURCE_TOO_LARGE`. The
workspace size is then 0. A long, thin source at the limit still needs a large
workspace, so a caller handling untrusted images also checks the size against
its memory budget.

The library does not automatically pick a cheaper filter or pre-shrink for
untrusted images, because that would silently change output and add a second
path.

### Rendering in steps

Each push and pop does a bounded amount of work, so a caller can render a
frame in slices, a few rows at a time, and yield to a UI or check for
cancellation between any two calls:

- A converter push computes L\*src and one horizontal blur pass for its row.
  A pop does one vertical blur pass and the intent and ditherer for one row.
  This is a fixed amount per pixel, because the hull test, the cusp search and
  the nearest-ink search are bounded loops.
- A resampler push does one horizontal pass. A pop convolves one output
  row's vertical window. The work is the visible width times the vertical
  taps. The taps grow with the vertical shrink ratio and the filter's support.
  At dst_height 1 the window is the whole source rectangle's height.
- The preview reducer and the packer work on one row per call.

No call makes a pass over the image beyond those windows. No stage adapts to
the rows it has seen. The intent's adaptation is per pixel. Init work depends on
the configuration, not on pixels. The one costly init, `epi_colour_panel_init`,
depends on the inks rather than the image, reports progress and can be
cancelled. Each call is bounded, but a push together with the pops it makes
ready need not be. Background rows above the placement are ready before any
push, and the converter's last push makes its last r + 1 rows ready. A caller
that slices by time therefore counts pops, not pushes.

The output depends only on the configurations and the input rows in order,
not on how the calls are scheduled. The rings are indexed by row number, so a
slot stores the same data whenever it is read. The ditherer's error rows change
only in pop, one row per call, top to bottom. The resampler's vertical weights
depend only on the output row. Pausing between any two calls changes nothing.
Popping later than the push contract asks also changes nothing, as long as no
push is refused. A refused push writes nothing and does not advance the row
count. There is no cancel call. A caller abandons a render by not calling
again. It starts another render by initialising over the same workspace.

### Output formats

Each converter row is W bytes, one ink code per pixel, mapped from the row of ink
indices. The preview and the panel's bytes are both computed from those codes.
There is therefore one route to each result, and one conversion can produce
both. The one other output,
undithered colours for a draft, is described under "Undithered rows".

`epi_pack_row` packs a row of codes for the panel:

| format | row bytes | content |
|---|---|---|
| `EPI_PACK_4BPP` | ⌈W/2⌉ | two codes per byte, high nibble first |
| `EPI_PACK_2BPP` | ⌈W/4⌉ | four codes per byte, most significant bits first |
| `EPI_PACK_1BPP` | ⌈W/8⌉ | eight codes per byte, most significant bit first |

The formats accept codes below 16, 4 and 2 respectively. The EL133UF1, with codes
up to 6, and 16-grey panels use 4 bpp. 4-grey panels use 2 bpp, and mono panels
use 1 bpp. `epi_pack_row` rejects a panel with a code too wide for the chosen
format, and a row that contains one. A partial last byte is padded with the
code of the lightest ink (largest measured Y), so padding shows as paper.

The reducer makes the preview, in either of two sets of colours. The **measured**
preview shows what the panel will display, in the measured colours that the
dithering used. It is therefore the realistic preview of the result. The
**nominal** preview uses the inks' ideal colours, for consumers that identify
inks by those colours.

### Preview reduction

The reducer (`src/epi_preview.c`) converts rows of ink codes to RGB888 rows, in
the inks' measured or nominal colours. Each side can be any size from 1 up to the
source's.

Each preview pixel is the area average of its source pixels in linear light,
which is what the eye does to fine dither at a distance. Averaging sRGB values
makes dithered areas too dark: equal black and white dots give 128, not 188.
Dithering at the preview's size would produce coarser dots than the panel's.

All arithmetic is integer, so the output is identical on every target:

- **Weights.** On one axis, source pixel i covers [i·dst, (i+1)·dst) and preview
  pixel j covers [j·src, (j+1)·src). The weight is their overlap.
- **Sum.** For each preview pixel and channel, a `uint64_t` sums
  linear × x weight × y weight, where linear is the ink's sRGB8 through
  `epi_srgb_to_lin_q16` (at most 2^16). The total weight is
  src_width·src_height, below 2^32, so the sum fits.
- **Mean.** The sum divided by the total weight, rounded to nearest, halves up.
- **sRGB8.** The nearest entry in `epi_srgb_to_lin_q16`, by binary search. An
  exact midpoint maps to the lower entry.

The table is strictly increasing, so one ink alone returns its exact sRGB8, and a
preview the size of the source equals the inks' colours exactly.

Since dst ≤ src, one source row finishes at most one preview row. The rest of
that source row starts the next. Pushes follow the converter's contract. A row
with a code outside the panel's inks is rejected with no change of state.

The workspace depends only on the preview's width:

| block | size |
|---|---|
| state, incl. a linear colour and validity flag per code | about 3.4 KB |
| sums | dst_width·3·8 B |
| finished row | dst_width·3 B |

A preview 300 wide needs 11,487 B where alignment is 8 bytes.

### Undithered rows

`epi_converter_pop_undithered` returns each row as W sRGB8 colours instead of
ink codes. This is a draft, typically rendered at a reduced size, whose look
predicts the full render. It runs every stage except S7. At each pixel it shows
S6's target, the colour the dither aims for. Dithering at the draft's size would
produce coarser dots than the panel's. The target needs no dots at all.

S2's σ stays in panel pixels, so at a reduced size the base blurs a larger
share of the image. Scaling σ with the draft's size moves the draft by under
0.2 ΔE against the full render, at half and quarter size on all three
built-in calibrations. The converter therefore keeps one kernel per panel.

The error diffusion aims to reproduce the target on average. The measured
preview's linear-light mean shows what it actually reaches. The two differ where
the error damping stops the dither from reaching its target. In mid greys,
light skin and brick they are up to 2–3 ΔE apart, mostly in a\*. The target is
linear sRGB in the inks' own space (an ink's target is its measured sRGB8
converted by `epi_srgb_to_lin_q16`). The colours are therefore the measured
ones, and there is no nominal option.

- **sRGB8.** Each channel is clamped to [0, 1] and encoded by the preview's
  rule: the nearest entry in `epi_srgb_to_lin_q16`, with an exact midpoint
  mapping to the lower one. A linear colour therefore produces the same code in
  the draft as in the preview. A target equal to an ink's colour, as white's
  is, produces that ink's measured sRGB8 exactly.
- **Grey.** The target is a Y between two levels. But the coverage toe (see
  "S7 on grey: coverage toe") sets the dither's share of the lighter level, so
  the toe is applied first. The two adjacent levels' measured linear colours
  are then mixed by that coverage, per channel, as the preview's mean mixes
  their dots. Without the toe, areas next to a level, which the dither leaves
  solid, would be mixed towards the other level.

A converter pops with one function, set by its first successful pop. An
undithered pop does not change the ditherer's error rows. A dithered row after
it would therefore diffuse error left over from an earlier row. So a call to the
other pop function is rejected (`EPI_ERR_INVALID_ARG`), with no change of state.

#!/usr/bin/env bash
# Run with GERBV=/absolute/path/to/gerbv bash test/run_layer_rotation_tests.sh
set -eu
: "${GERBV:?Set GERBV to the gerbv executable}"
tmp=$(mktemp -d)
trap 'rm -f "$tmp"/{pads.gbr,rotated.gbr,original.png,export.png,mask.png,rect.dxf,oval.gbr,region.gbr,project.gvp,point.gbr,merged.gbr,keep.gbr}; rmdir "$tmp"' EXIT

cat > "$tmp/pads.gbr" <<'EOF'
G04 Rect pad with circular hole, rect hole, rect D01 draw, obrounds, pentagon with hole*
%FSLAX26Y26*%
%MOIN*%
%ADD10R,0.220X0.100X0.032*%
%ADD11O,0.080X0.250*%
%ADD12O,0.260X0.120*%
%ADD13P,0.200X5X18X0.050*%
%ADD14R,0.160X0.090X0.040X0.025*%
%ADD15R,0.040X0.020*%
%ADD16C,0.180X0.080X0.030*%
D10*
X300000Y200000D03*
D11*
X650000Y200000D03*
D12*
X300000Y650000D03*
D13*
X650000Y650000D03*
D14*
X-300000Y200000D03*
D16*
X-600000Y200000D03*
D15*
X-500000Y-250000D02*
X-100000Y-450000D01*
M02*
EOF

if command -v magick >/dev/null 2>&1; then
    im=magick
elif command -v convert >/dev/null 2>&1 && convert -version 2>/dev/null | grep -q ImageMagick; then
    im=convert
else
    echo "SKIP: ImageMagick (magick or convert) not found" >&2
    exit 77
fi

# Use the same viewport for both renders. Allow a one-pixel difference
# at edges due to rounding of exported coordinates and rasterization.
render() {
    "$GERBV" -x png -D 400 -B 0 -W 2.4x2.4 -O -1.2x-1.2 -o "$tmp/mask.png" "$@"
    "$im" "$tmp/mask.png" -threshold 1% "$tmp/$image.png"
}
check_covered() {
    outside=$("$im" "$tmp/$1.png" \( "$tmp/$2.png" -morphology Dilate Square:1 \) \
        -compose MinusSrc -composite -format '%[fx:maxima]' info:)
    test "$outside" = 0 || { echo "Geometry mismatch at $angle degrees"; exit 1; }
}
for angle in 0 -18 45 -37.1234 90 180 270 360 405.25; do
    "$GERBV" -x rs274x -r "$angle" -o "$tmp/rotated.gbr" "$tmp/pads.gbr"
    test "$(grep -c 'D03[*]' "$tmp/rotated.gbr")" = 6
    # Verify polygon aperture never emits a negative rotation angle
    if grep -E '^%ADD[0-9]+P,.*X-' "$tmp/rotated.gbr"; then
        echo "Negative polygon rotation at $angle degrees"
        exit 1
    fi
    image=original render -r "$angle" "$tmp/pads.gbr"
    image=export render "$tmp/rotated.gbr"
    test "$("$im" "$tmp/original.png" -format '%[fx:maxima]' info:)" = 1
    check_covered original export
    check_covered export original
    echo "PASS: $angle degrees"
done

# Six pads, four holes and one track must survive as separate outlines.
for angle in 0 45 -37.1234 90; do
    "$GERBV" -x dxf -r "$angle" -o "$tmp/rect.dxf" "$tmp/pads.gbr"
    test "$(grep -c '^LWPOLYLINE' "$tmp/rect.dxf")" = 8
    test "$(grep -c '^CIRCLE' "$tmp/rect.dxf")" = 3
done
echo "PASS: DXF pad, hole and track counts"

# A G37 following a rectangular aperture is not a rectangular D01 draw.
cat > "$tmp/region.gbr" <<'EOF'
%FSLAX26Y26*%
%MOIN*%
%ADD10R,0.04X0.02*%
D10*
G36*
X100000Y100000D02*
X500000Y200000D01*
X300000Y400000D01*
X100000Y100000D01*
G37*
X100000Y100000D02*
X500000Y200000D01*
M02*
EOF
"$GERBV" -x rs274x -r 45 -o "$tmp/rotated.gbr" "$tmp/region.gbr"
test "$(grep -c 'G36[*]' "$tmp/rotated.gbr")" = 2
"$GERBV" -x dxf -r 45 -o "$tmp/rect.dxf" "$tmp/region.gbr"
awk '/AcDbPolyline/ { getline; if ($1 != 90) exit 1; getline; count[$1]++ }
     END { if (count[3] != 1 || count[6] != 1) exit 1 }' "$tmp/rect.dxf"
echo "PASS: original region and rotated D01 in Gerber and DXF"

# Check both project layers. Coordinates and apertures already include scale.
cat > "$tmp/point.gbr" <<'EOF'
%FSLAX26Y26*%
%MOIN*%
%ADD10C,0.02*%
D10*
X100000Y100000D03*
M02*
EOF
cat > "$tmp/project.gvp" <<'EOF'
(gerbv-file-version! "2.0A")
(define-layer! 1 (cons 'filename "point.gbr") (cons 'visible #t)
  (cons 'translate #(0.5 0.25)) (cons 'rotation #(-0.7853981633974483)))
(define-layer! 0 (cons 'filename "point.gbr") (cons 'visible #t)
  (cons 'scale #(1.5 1.5)))
EOF
"$GERBV" -p "$tmp/project.gvp" -x rs274x -o "$tmp/merged.gbr"
grep -Eq 'X0*150000Y0*150000D03' "$tmp/merged.gbr"
grep -Eq 'X0*641421Y0*250000D03' "$tmp/merged.gbr"
grep -q 'C,0.0300' "$tmp/merged.gbr"
if grep -q '^%SF' "$tmp/merged.gbr"; then exit 1; fi
echo "PASS: per-layer transforms applied once in project export"

# A failed transformation must not truncate an existing file.
sed 's/ADD10R/ADD10O/' "$tmp/region.gbr" > "$tmp/oval.gbr"
echo keep > "$tmp/keep.gbr"
if "$GERBV" -x rs274x -r 45 -o "$tmp/keep.gbr" "$tmp/oval.gbr"; then exit 1; fi
test "$(cat "$tmp/keep.gbr")" = keep
echo "PASS: unsupported rotated draw leaves destination intact"

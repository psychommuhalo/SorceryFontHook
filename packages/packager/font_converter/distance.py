"""RGB-packed distance fonts with native Western bitmap glyphs."""
from __future__ import annotations
import math
import struct
from PIL import Image
from .format_profiles import encode_distance_font
from .format_profiles.sfhsdf01 import _records
from .model import GeneratedGlyph, round_away
from .ktx import encode_rgb8_png

SIDE = 4096
# AP_Font_Run expands the quad by four atlas texels per edge. Reserve both
# neighbors' expanded footprints plus one bilinear guard texel on each side.
QUAD_BORDER = 5

def prepare_vector_font(source, output, codepoints, oblique=False):
    from fontTools import subset
    from fontTools.ttLib import TTFont
    from fontTools.pens.recordingPen import DecomposingRecordingPen
    from fontTools.pens.transformPen import TransformPen
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.pens.t2CharStringPen import T2CharStringPen
    with TTFont(source) as font:
        options = subset.Options()
        options.hinting = False
        selector = subset.Subsetter(options=options)
        selector.populate(unicodes=codepoints)
        selector.subset(font)
        if oblique:
            glyph_set = font.getGlyphSet()
            transformed = {}
            for name in font.getGlyphOrder():
                recording = DecomposingRecordingPen(glyph_set)
                glyph_set[name].draw(recording)
                advance = font['hmtx'][name][0]
                if 'glyf' in font:
                    pen = TTGlyphPen(None)
                    recording.replay(TransformPen(pen,(1,0,.2,1,0,0)))
                    transformed[name] = pen.glyph()
                else:
                    top = font['CFF '].cff.topDictIndex[0]
                    original = top.CharStrings[name]
                    pen = T2CharStringPen(advance-getattr(original.private,'nominalWidthX',0),None)
                    recording.replay(TransformPen(pen,(1,0,.2,1,0,0)))
                    transformed[name] = pen.getCharString(original.private,original.globalSubrs)
            # All composite outlines are observed before any base is changed.
            for name, glyph in transformed.items():
                if 'glyf' in font:
                    font['glyf'][name] = glyph
                    glyph.recalcBounds(font['glyf'])
                    font['hmtx'][name] = (font['hmtx'][name][0],getattr(glyph,'xMin',0))
                else:
                    top.CharStrings[name] = glyph
        font.recalcTimestamp = False
        font.save(output)

def glyphs_from_atlas(document, image, calibration, template_uv, advances, bold=False):
    atlas = document['atlas']
    if atlas['yOrigin'] != 'top' or atlas['size'] <= 0 or image.mode != 'L':
        raise ValueError('distance atlas must be top-origin grayscale')
    em = calibration['pixel_size'] / template_uv
    baseline = calibration['baseline_shift_px'] / template_uv
    result = {}
    for row in document['glyphs']:
        cp = row['unicode']
        if cp in result or cp not in advances:
            raise ValueError(f'unexpected distance glyph U+{cp:04X}')
        if 'planeBounds' not in row:
            result[cp] = GeneratedGlyph(cp,advances[cp],0,0,0,0,0,0,0,0,0,b'')
            continue
        a, p = row['atlasBounds'], row['planeBounds']
        x, y = math.floor(a['left']), math.floor(a['top'])
        right, bottom = math.ceil(a['right']), math.ceil(a['bottom'])
        if x < 0 or y < 0 or right > image.width or bottom > image.height:
            raise ValueError(f'distance glyph U+{cp:04X} outside atlas')
        # Atlas bounds lie on half pixels. Expand geometry with the crop so
        # native UV interpolation still addresses precisely the same outline.
        bounds = (p['left']-(a['left']-x)/atlas['size'],
                  p['top']-(a['top']-y)/atlas['size'],
                  p['right']+(right-a['right'])/atlas['size'],
                  p['bottom']+(bottom-a['bottom'])/atlas['size'])
        mask = image.crop((x,y,right,bottom))
        if bold:
            # A 1% em outline dilation, in distance space. Unlike bitmap
            # MaxFilter this does not quantize boldness to whole source pixels.
            bias = round_away(atlas['size']*.01/8*255)
            mask = mask.point([min(255,value+bias) for value in range(256)])
        result[cp] = GeneratedGlyph(cp,advances[cp],round_away(bounds[0]*em),
            round_away(bounds[1]*em+baseline),round_away(bounds[2]*em),
            round_away(bounds[3]*em+baseline),0,0,0,mask.width,mask.height,mask.tobytes())
    return result

def pack_distance_font(codepoints, native, native_image, distance_glyphs, uv_scale, *, compress_level=6):
    """Preserve native metrics/relationships; pack three independent SDF planes.

    x/SIDE == 0 is the original bitmap plane, 1/2/3 select R/G/B SDF.
    The runtime expands the RGB8 PNG to KTX before passing it to the game.
    """
    if not math.isfinite(uv_scale) or not 0 < uv_scale <= 1:
        raise ValueError('invalid distance UV scale')
    uv_scale = struct.unpack('<f',struct.pack('<f',uv_scale))[0]
    native_header, native_rows = _records(native)
    native_by_cp = {g[0]:g for g in native_rows}
    tiles = []
    native_count = 0
    order = list(dict.fromkeys((*codepoints, *(g[0] for g in native_rows))))
    for cp in order:
        if cp not in native_by_cp:
            if cp not in distance_glyphs:
                raise ValueError(f'missing distance glyph U+{cp:04X}')
            g = distance_glyphs[cp]
            record = (g.codepoint,g.x_advance,g.offset_x,g.offset_y,g.box_right,g.box_bottom,0,0,g.tail)
            tiles.append((record,Image.frombytes('L',(g.mask_width,g.mask_height),g.mask_bytes),True))
            continue
        g = native_by_cp[cp]
        native_count += 1
        width, height = g[4]-g[2], g[5]-g[3]
        if width < 0 or height < 0:
            raise ValueError('negative native glyph extent')
        mask_width = max(1,round_away(width*uv_scale)) if width and height else 0
        mask_height = max(1,round_away(height*uv_scale)) if width and height else 0
        mask = Image.new('L', (0, 0))
        if mask_width:
            # Float32 UV multiplication can put an integral pixel edge a few
            # millionths above the integer; do not add a spurious black column.
            old_width = math.ceil(width*native_header[9]-1e-5)
            old_height = math.ceil(height*native_header[9]-1e-5)
            if g[6]+old_width > native_image.width or g[7]+old_height > native_image.height:
                raise ValueError(f'native glyph U+{cp:04X} outside atlas')
            image = native_image.crop((g[6],g[7],g[6]+old_width,g[7]+old_height))
            mask = image.resize((mask_width, mask_height), Image.Resampling.LANCZOS)
        tiles.append((g, mask, False))
    planes = [Image.new('L',(SIDE,SIDE)) for _ in range(3)]
    cursors = [[QUAD_BORDER,QUAD_BORDER,0] for _ in range(3)]
    packed = {}
    # Native glyphs reserve plane R first. Height sorting limits shelf waste.
    for glyph, mask, sdf in sorted(tiles,key=lambda t:(t[2],-t[1].height,-t[1].width,t[0][0])):
        if not mask.width:
            packed[glyph[0]] = (*glyph[:6],0,0,glyph[8])
            continue
        w = max(mask.width,math.ceil((glyph[4]-glyph[2])*uv_scale))
        h = max(mask.height,math.ceil((glyph[5]-glyph[3])*uv_scale))
        options = []
        for plane in (range(3) if sdf else (0,)):
            x,y,row_height = cursors[plane]
            if x+w+QUAD_BORDER >= SIDE:
                x,y,row_height = QUAD_BORDER,y+row_height+2*QUAD_BORDER,0
            if x+w+QUAD_BORDER < SIDE and y+h+QUAD_BORDER < SIDE:
                options.append((y+h,plane,x,y,max(row_height,h)))
        if not options:
            raise ValueError(f'distance atlas full at U+{glyph[0]:04X}')
        _,plane,x,y,row_height = min(options)
        cursors[plane] = [x+w+2*QUAD_BORDER,y,row_height]
        planes[plane].paste(mask,(x,y))
        packed[glyph[0]] = (*glyph[:6],x+(plane+1)*SIDE if sdf else x,y,glyph[8])
    output = encode_distance_font(native, native_header, (packed[cp] for cp in order), SIDE, uv_scale)
    atlas = encode_rgb8_png(Image.merge('RGB', planes), compress_level=compress_level)
    return output,atlas,{'native_glyphs':native_count,
        'distance_glyphs':len(order)-native_count,'glyphs':len(order),'atlas_size':SIDE,
        'uv_scale':uv_scale,'distance_range':8,'mode':'RGB','container':'PNG_RGB8'}

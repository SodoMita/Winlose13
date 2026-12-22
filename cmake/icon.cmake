# Rasterise one SVG icon to lossless WebP:
#   cmake -DKIND=glyphs|apps -DSVG=in.svg -DOUT=out.webp -DRSVG_CONVERT=.. -DCWEBP=.. -P icon.cmake
set(input ${SVG})
if(KIND STREQUAL "glyphs")
    # Glyphs are tinted at run time (only alpha matters) and drawn a little thinner.
    set(size 64)
    file(READ ${SVG} text)
    string(REPLACE "stroke-width=\"2\"" "stroke-width=\"1.8\"" text "${text}")
    set(input ${OUT}.svg)
    file(WRITE ${input} "${text}")
else()
    set(size 128)
endif()

# Pick an encoder: cwebp (preferred) -> ffmpeg -> python3+Pillow.
set(encoder "")
if(CWEBP AND EXISTS "${CWEBP}")
    set(encoder cwebp)
elseif(FFMPEG AND EXISTS "${FFMPEG}")
    set(encoder ffmpeg)
    set(FFMPEG_BIN ${FFMPEG})
else()
    find_program(_ffmpeg ffmpeg)
    find_program(_python3 python3)
    if(_ffmpeg)
        set(encoder ffmpeg)
        set(FFMPEG_BIN ${_ffmpeg})
    elseif(_python3)
        set(encoder python3)
        set(PYTHON3_BIN ${_python3})
    endif()
endif()

if(encoder STREQUAL "cwebp")
    execute_process(
        COMMAND ${RSVG_CONVERT} -w ${size} -h ${size} ${input}
        COMMAND ${CWEBP} -quiet -lossless -exact -z 9 -o ${OUT} -- -
        RESULTS_VARIABLE results)
    set(ok "0;0")
elseif(encoder STREQUAL "ffmpeg")
    # Fallback: rsvg-convert renders PNG, ffmpeg encodes lossless WebP.
    set(png ${OUT}.png)
    execute_process(
        COMMAND ${RSVG_CONVERT} -w ${size} -h ${size} -o ${png} ${input}
        RESULT_VARIABLE r1)
    if(r1 EQUAL 0)
        execute_process(
            COMMAND ${FFMPEG_BIN} -y -loglevel error -i ${png} -lossless 1 -compression_level 6 ${OUT}
            RESULT_VARIABLE r2)
    else()
        set(r2 1)
    endif()
    file(REMOVE ${png})
    set(results "${r1};${r2}")
    set(ok "0;0")
elseif(encoder STREQUAL "python3")
    # Last resort: Python/Pillow encodes lossless WebP.
    set(png ${OUT}.png)
    execute_process(
        COMMAND ${RSVG_CONVERT} -w ${size} -h ${size} -o ${png} ${input}
        RESULT_VARIABLE r1)
    if(r1 EQUAL 0)
        execute_process(
            COMMAND ${PYTHON3_BIN} -c "from PIL import Image; Image.open('${png}').save('${OUT}', 'WEBP', lossless=True, quality=100, method=6, exact=True)"
            RESULT_VARIABLE r2)
    else()
        set(r2 1)
    endif()
    file(REMOVE ${png})
    set(results "${r1};${r2}")
    set(ok "0;0")
else()
    message(FATAL_ERROR "could not convert ${SVG}: no WebP encoder found (need cwebp, ffmpeg, or python3+Pillow)")
endif()

if(KIND STREQUAL "glyphs")
    file(REMOVE ${input})
endif()
if(NOT results STREQUAL "${ok}")
    file(REMOVE ${OUT})
    message(FATAL_ERROR "could not convert ${SVG} (exit codes ${results})")
endif()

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

execute_process(
    COMMAND ${RSVG_CONVERT} -w ${size} -h ${size} ${input}
    COMMAND ${CWEBP} -quiet -lossless -exact -z 9 -o ${OUT} -- -
    RESULTS_VARIABLE results)

if(KIND STREQUAL "glyphs")
    file(REMOVE ${input})
endif()
if(NOT results STREQUAL "0;0")
    file(REMOVE ${OUT})
    message(FATAL_ERROR "could not convert ${SVG} (exit codes ${results})")
endif()

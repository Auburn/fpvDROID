# cmake -DIN=FILE -DOUT=x.gen.cpp -DHEADER=shell/osd_font.h -DNAME=kOsdFont -P embed.cmake: a file as C++, so that the
# program needs none beside it. As a string's escapes, as ui/embed.cmake makes the fonts.
file(READ ${IN} hex HEX)
file(SIZE ${IN} bytes)
string(REGEX REPLACE "(..)" "\\\\x\\1" hex "${hex}")
file(WRITE ${OUT} "// made by shell/embed.cmake\n#include \"${HEADER}\"\n\nnamespace kp::desk {\n\n"
     "const size_t ${NAME}Bytes = ${bytes};\nconst unsigned char ${NAME}[] =\n\"${hex}\";\n\n}  // namespace kp::desk\n")

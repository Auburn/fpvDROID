# cmake -DIN=FILE -DOUT=x.gen.cpp -DHEADER=shell/osd_font.h -DNAME=kOsdFont -P embed.cmake: a file as C++ (NAME, and
# NAMEBytes: how many), so that the program needs none beside it. As a string's escapes: a compiler takes seconds over a list
# of 400 000 numbers.
file(READ ${IN} hex HEX)
file(SIZE ${IN} bytes)
string(REGEX REPLACE "(..)" "\\\\x\\1" hex "${hex}")
file(WRITE ${OUT} "// made by cmake/embed.cmake\n#include \"${HEADER}\"\n\nnamespace kp::desk {\n\n"
     "const size_t ${NAME}Bytes = ${bytes};\nconst unsigned char ${NAME}[] =\n\"${hex}\";\n\n}  // namespace kp::desk\n")

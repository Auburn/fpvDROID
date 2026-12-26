# cmake -DOUT=fonts.gen.cpp -DFOLDER=assets/fonts -P embed.cmake: the fonts as C++, so that the program needs no files
# beside it. As a string's escapes: a compiler takes seconds over a list of 400 000 numbers.
set(text "// made by ui/embed.cmake\n#include \"ui/fonts.h\"\n\nnamespace kp::desk {\n\n")
foreach(name Inter-Regular Inter-Medium)
  string(REPLACE "-" "" id ${name})
  file(READ ${FOLDER}/${name}.ttf hex HEX)
  file(SIZE ${FOLDER}/${name}.ttf bytes)
  string(REGEX REPLACE "(..)" "\\\\x\\1" hex "${hex}")
  string(APPEND text "const size_t k${id}Bytes = ${bytes};\nconst unsigned char k${id}[] =\n\"${hex}\";\n\n")
endforeach()
string(APPEND text "}  // namespace kp::desk\n")
file(WRITE ${OUT} "${text}")

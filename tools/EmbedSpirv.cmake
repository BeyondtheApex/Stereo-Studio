file(READ "${FILE_BASE}.spv" bytes HEX)
string(REGEX REPLACE "(..)(..)(..)(..)" "0x\\4\\3\\2\\1u,\n" words "${bytes}")
file(WRITE "${FILE_BASE}.inc" "${words}")

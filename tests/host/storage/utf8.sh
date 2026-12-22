# mcopy and mtype both need UTF-8 for the Japanese fixture names.
# Minimal Linux installations may only provide C.UTF-8.
export LC_ALL=${LC_ALL:-en_US.UTF-8}
if [ "$(locale charmap 2>/dev/null)" != UTF-8 ] &&
   [ "$(LC_ALL=C.UTF-8 locale charmap 2>/dev/null)" = UTF-8 ]; then
    export LC_ALL=C.UTF-8
fi

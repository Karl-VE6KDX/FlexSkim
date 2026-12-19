# Builds the web page from web/src: every line "@@include <file>" is replaced by that file (relative to web/src).
# cmake -DSRC=<web/src> -DOUT=<index.html> -P assemble.cmake
file(READ "${SRC}/index.html" page)
string(REGEX MATCHALL "@@include [^\n]+" incs "${page}")
foreach(inc ${incs})
  string(REPLACE "@@include " "" f "${inc}")
  string(STRIP "${f}" f)
  file(READ "${SRC}/${f}" body)
  string(REPLACE "${inc}\n" "${body}" page "${page}")
endforeach()
file(WRITE "${OUT}" "${page}")

AC_INIT([chess-harness], [0.1])
AM_INIT_AUTOMAKE([foreign -Wall -Werror subdir-objects])
AC_PROG_CC
dnl libcurl + yyjson are for the Lichess client; board itself needs only libc.
PKG_CHECK_MODULES([CURL], [libcurl])
PKG_CHECK_MODULES([YYJSON], [yyjson])
AC_CONFIG_FILES([Makefile])
AC_OUTPUT

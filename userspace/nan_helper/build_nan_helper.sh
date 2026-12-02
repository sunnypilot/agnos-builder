#!/bin/bash -e
cd /tmp/agnos/nan_helper
clang -O2 -Wall -Wextra -Werror \
  $(pkg-config --cflags libnl-3.0 libnl-genl-3.0 openssl) \
  -o /tmp/agnos/agnos-nan-helper \
  agnos-nan-helper.c \
  $(pkg-config --libs libnl-3.0 libnl-genl-3.0 openssl)
strip /tmp/agnos/agnos-nan-helper

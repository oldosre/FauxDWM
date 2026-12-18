# Build fauxwm, the Linux / X11 edition. Needs the development packages for
#   libx11 libxrender libxcomposite libxdamage libxfixes libxext libxrandr cairo
# (Debian/Ubuntu: apt install build-essential pkg-config libx11-dev libxrender-dev libxcomposite-dev \
#                 libxdamage-dev libxfixes-dev libxext-dev libxrandr-dev libcairo2-dev)
CXX      ?= g++
PREFIX   ?= /usr/local
PKGS      = x11 xrender xcomposite xdamage xfixes xext xrandr cairo
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++17 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I.. -I. $(shell pkg-config --cflags $(PKGS))
LDLIBS    = $(shell pkg-config --libs $(PKGS))

fauxwm: fauxwm.cpp fxplat_x11.h ../fxcore.h ../fxthemes.h ../fxmetacity.h ../fxmsstyles.h ../fxluna.h ../fxgpu.h
	$(CXX) $(CXXFLAGS) fauxwm.cpp -o $@ $(LDLIBS)

install: fauxwm
	install -Dm755 fauxwm $(DESTDIR)$(PREFIX)/bin/fauxwm
	install -Dm644 fauxwm.desktop $(DESTDIR)/usr/share/xsessions/fauxwm.desktop

clean:
	rm -f fauxwm
.PHONY: install clean

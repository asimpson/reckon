PKG_CONFIG ?= pkg-config
PREFIX ?= /usr/local
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++20 -Wall $(shell $(PKG_CONFIG) --cflags libqalculate gmp mpfr)
LDLIBS += $(shell $(PKG_CONFIG) --libs libqalculate)

ifeq ($(shell uname),Darwin)

APP = Reckon.app/Contents
all: $(APP)/MacOS/Reckon

$(APP)/MacOS/Reckon: core.cpp core.h macos.mm Info.plist icon.svg
	mkdir -p $(APP)/MacOS $(APP)/Resources
	cp Info.plist $(APP)/
	mkdir -p Reckon.iconset
	for size in 16 32 128 256 512; do \
		rsvg-convert -w $$size -h $$size icon.svg -o Reckon.iconset/icon_$${size}x$$size.png; \
		rsvg-convert -w $$((size * 2)) -h $$((size * 2)) icon.svg -o Reckon.iconset/icon_$${size}x$$size@2x.png; \
	done
	/usr/bin/iconutil -c icns Reckon.iconset -o $(APP)/Resources/Reckon.icns && rm -r Reckon.iconset
	$(CXX) $(CXXFLAGS) -fobjc-arc core.cpp macos.mm -o $@ $(LDFLAGS) $(LDLIBS) -framework Cocoa

install: all
	mkdir -p $(PREFIX)/Applications
	cp -R Reckon.app $(PREFIX)/Applications/

else

all: reckon

reckon: CXXFLAGS += $(shell $(PKG_CONFIG) --cflags gtk4)
reckon: LDLIBS += $(shell $(PKG_CONFIG) --libs gtk4)
reckon: core.cpp core.h linux.cpp
	$(CXX) $(CXXFLAGS) core.cpp linux.cpp -o $@ $(LDFLAGS) $(LDLIBS)

install: all
	install -Dm755 reckon $(PREFIX)/bin/reckon
	install -Dm644 dev.asimpson.reckon.desktop $(PREFIX)/share/applications/dev.asimpson.reckon.desktop
	install -Dm644 icon.svg $(PREFIX)/share/icons/hicolor/scalable/apps/dev.asimpson.reckon.svg

endif

check: core.cpp core.h core_test.cpp
	$(CXX) $(CXXFLAGS) core.cpp core_test.cpp -o core_test $(LDFLAGS) $(LDLIBS)
	./core_test

clean:
	rm -rf reckon Reckon.app core_test

.PHONY: all install check clean

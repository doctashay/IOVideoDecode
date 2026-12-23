CFLAGS ?= -O2
FLAGS = -std=c99 -Wall -Wextra -Wno-missing-field-initializers -Iinclude $(CPPFLAGS) $(CFLAGS)
BUILD ?= build
PREFIX ?= /usr/local
DESTDIR ?=
FRAMEWORKDIR ?= $(PREFIX)/Library/Frameworks
INSTALL ?= install
INSTALL_NAME_TOOL ?= install_name_tool
FRAMEWORK = $(BUILD)/libvideoaccel.framework
VERSION = $(FRAMEWORK)/Versions/A
HEADERS = $(wildcard include/libvideoaccel/*.h)
OBJECTS = $(BUILD)/client.o $(BUILD)/video.o $(BUILD)/rdnvd_h264.o $(BUILD)/async.o $(BUILD)/pool.o $(BUILD)/gl.o $(BUILD)/iokit.o
LIBS = -framework IOKit -framework CoreFoundation
PKG_CONFIG ?= pkg-config
ifeq ($(SOFTWARE),1)
BUILD := $(BUILD)-software
OBJECTS += $(BUILD)/software.o
PRIVATE_REQUIRES = libavcodec libavutil
CPPFLAGS += -DIOVD_SOFTWARE $(shell $(PKG_CONFIG) --cflags libavcodec libavutil)
LIBS += $(shell $(PKG_CONFIG) --libs libavcodec libavutil)
endif
INSTALL_NAME ?= @executable_path/../Frameworks/libvideoaccel.framework/Versions/A/libvideoaccel
RELEASE := $(shell awk '$$2 == "IOVD_LIBRARY_VERSION" {gsub(/"/,"",$$3); print $$3}' include/libvideoaccel/videoaccel.h)
DYLIB = libvideoaccel.1.dylib
SHARED_FLAGS = -dynamiclib -compatibility_version 1 -current_version $(RELEASE) \
               -exported_symbols_list src/exports -Wl,-headerpad_max_install_names
ROOT = $(DESTDIR)$(PREFIX)
INSTALLED_FRAMEWORK = $(DESTDIR)$(FRAMEWORKDIR)/libvideoaccel.framework

define framework_layout
	$(INSTALL) -d "$(1)/Versions/A/Headers" "$(1)/Versions/A/Resources"
	$(INSTALL) -m 644 $(HEADERS) "$(1)/Versions/A/Headers/"
	$(INSTALL) -m 644 Info.plist "$(1)/Versions/A/Resources/"
	ln -sfn A "$(1)/Versions/Current"
	ln -sfn Versions/Current/Headers "$(1)/Headers"
	ln -sfn Versions/Current/Resources "$(1)/Resources"
	ln -sfn Versions/Current/libvideoaccel "$(1)/libvideoaccel"
endef

.PHONY: all packets framework examples test check check-gl install clean
all: framework examples $(BUILD)/videoaccel-info
framework: $(VERSION)/libvideoaccel
examples: $(BUILD)/probe $(BUILD)/decode

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: src/%.c src/transport.h src/gpu.h src/stream.h src/rdnvd_h264.h $(HEADERS) | $(BUILD)
	$(CC) $(FLAGS) -c $< -o $@

$(BUILD)/libvideoaccel.a: $(OBJECTS)
	$(AR) rcs $@ $(OBJECTS)

$(BUILD)/$(DYLIB): $(OBJECTS) src/exports Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) $(SHARED_FLAGS) -install_name @loader_path/$(DYLIB) \
	    -o $@ $(OBJECTS) $(LIBS)

$(BUILD)/libvideoaccel.dylib: $(BUILD)/$(DYLIB)
	ln -sfn $(DYLIB) $@

$(VERSION)/libvideoaccel: $(OBJECTS) $(HEADERS) Info.plist src/exports Makefile
	$(call framework_layout,$(FRAMEWORK))
	$(CC) $(CFLAGS) $(LDFLAGS) $(SHARED_FLAGS) -install_name "$(INSTALL_NAME)" \
	    -o $@ $(OBJECTS) $(LIBS)

$(BUILD)/videoaccel-info: tools/videoaccel-info.c examples/red_frame.h $(BUILD)/libvideoaccel.dylib
	$(CC) $(FLAGS) $(LDFLAGS) -Iexamples -Wl,-headerpad_max_install_names \
	    $< $(BUILD)/libvideoaccel.dylib -o $@

$(BUILD)/decode: examples/red_frame.h
$(BUILD)/%: examples/%.c $(BUILD)/libvideoaccel.a
	$(CC) $(FLAGS) $(LDFLAGS) $< $(BUILD)/libvideoaccel.a $(LIBS) -o $@

install: framework $(BUILD)/videoaccel-info $(BUILD)/libvideoaccel.a
	$(INSTALL) -d "$(ROOT)/bin" "$(ROOT)/lib/pkgconfig" "$(ROOT)/include/libvideoaccel" \
	    "$(DESTDIR)$(FRAMEWORKDIR)" "$(ROOT)/share/doc/libvideoaccel"
	$(INSTALL) -m 644 $(HEADERS) "$(ROOT)/include/libvideoaccel/"
	$(INSTALL) -m 644 $(BUILD)/libvideoaccel.a "$(ROOT)/lib/"
	$(INSTALL) -m 755 $(BUILD)/$(DYLIB) "$(ROOT)/lib/"
	$(INSTALL_NAME_TOOL) -id "$(PREFIX)/lib/$(DYLIB)" "$(ROOT)/lib/$(DYLIB)"
	ln -sfn $(DYLIB) "$(ROOT)/lib/libvideoaccel.dylib"
	$(INSTALL) -m 755 $(BUILD)/videoaccel-info "$(ROOT)/bin/"
	$(INSTALL_NAME_TOOL) -change @loader_path/$(DYLIB) "$(PREFIX)/lib/$(DYLIB)" "$(ROOT)/bin/videoaccel-info"
	$(call framework_layout,$(INSTALLED_FRAMEWORK))
	$(INSTALL) -m 755 $(VERSION)/libvideoaccel "$(INSTALLED_FRAMEWORK)/Versions/A/"
	sed -e 's|@REQUIRES@|$(PRIVATE_REQUIRES)|g' -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@VERSION@|$(RELEASE)|g' libvideoaccel.pc.in \
	    > "$(BUILD)/libvideoaccel.pc"
	$(INSTALL) -m 644 "$(BUILD)/libvideoaccel.pc" "$(ROOT)/lib/pkgconfig/"
	$(INSTALL) -m 644 LICENSE ABI.txt "$(ROOT)/share/doc/libvideoaccel/"

$(BUILD)/conformance: tests/packet64.h tests/conformance.c src/client.c src/async.c src/video.c src/rdnvd_h264.c src/transport.h src/gpu.h src/stream.h src/rdnvd_h264.h $(HEADERS) | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -Isrc tests/conformance.c src/client.c src/async.c src/video.c src/rdnvd_h264.c -UIOVD_SOFTWARE -lpthread -o $@

$(BUILD)/gl-test: tests/gl.c tests/packet64.h examples/red_frame.h $(BUILD)/libvideoaccel.a
	$(CC) $(FLAGS) $(LDFLAGS) -Iexamples $< $(BUILD)/libvideoaccel.a $(LIBS) -framework OpenGL -o $@

$(BUILD)/packets: tests/packets.c $(BUILD)/libvideoaccel.a
	$(CC) $(FLAGS) $(LDFLAGS) $< $(BUILD)/libvideoaccel.a $(LIBS) \
	    $(shell $(PKG_CONFIG) --cflags --libs libavformat libavcodec libavutil) -o $@

packets: $(BUILD)/packets

check-gl: $(BUILD)/gl-test
	$(BUILD)/gl-test

test: $(BUILD)/conformance
	$(BUILD)/conformance

check: test examples $(BUILD)/videoaccel-info
	$(BUILD)/probe
	$(BUILD)/decode
	$(BUILD)/videoaccel-info
	$(BUILD)/videoaccel-info --self-test

clean:
	rm -rf build

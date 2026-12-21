CFLAGS ?= -O2
FLAGS = -std=c99 -Wall -Wextra -Wno-missing-field-initializers -Iinclude $(CPPFLAGS) $(CFLAGS)
BUILD ?= build
PREFIX ?= /usr/local
DESTDIR ?=
FRAMEWORKDIR ?= $(PREFIX)/Library/Frameworks
INSTALL ?= install
INSTALL_NAME_TOOL ?= install_name_tool
FRAMEWORK = $(BUILD)/IOVideoDecode.framework
VERSION = $(FRAMEWORK)/Versions/A
HEADERS = $(wildcard include/IOVideoDecode/*.h)
OBJECTS = $(BUILD)/client.o $(BUILD)/iokit.o
LIBS = -framework IOKit -framework CoreFoundation
INSTALL_NAME ?= @executable_path/../Frameworks/IOVideoDecode.framework/Versions/A/IOVideoDecode
RELEASE := $(shell awk '$$2 == "IOVD_LIBRARY_VERSION" {gsub(/"/,"",$$3); print $$3}' include/IOVideoDecode/IOVideoDecode.h)
DYLIB = libIOVideoDecode.1.dylib
SHARED_FLAGS = -dynamiclib -compatibility_version 1 -current_version $(RELEASE) \
               -exported_symbols_list src/exports -Wl,-headerpad_max_install_names
ROOT = $(DESTDIR)$(PREFIX)
INSTALLED_FRAMEWORK = $(DESTDIR)$(FRAMEWORKDIR)/IOVideoDecode.framework

define framework_layout
	$(INSTALL) -d "$(1)/Versions/A/Headers" "$(1)/Versions/A/Resources"
	$(INSTALL) -m 644 $(HEADERS) "$(1)/Versions/A/Headers/"
	$(INSTALL) -m 644 Info.plist "$(1)/Versions/A/Resources/"
	ln -sfn A "$(1)/Versions/Current"
	ln -sfn Versions/Current/Headers "$(1)/Headers"
	ln -sfn Versions/Current/Resources "$(1)/Resources"
	ln -sfn Versions/Current/IOVideoDecode "$(1)/IOVideoDecode"
endef

.PHONY: all framework examples test check install clean
all: framework examples $(BUILD)/iovdinfo
framework: $(VERSION)/IOVideoDecode
examples: $(BUILD)/probe $(BUILD)/decode

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: src/%.c src/transport.h $(HEADERS) | $(BUILD)
	$(CC) $(FLAGS) -c $< -o $@

$(BUILD)/libIOVideoDecode.a: $(OBJECTS)
	$(AR) rcs $@ $(OBJECTS)

$(BUILD)/$(DYLIB): $(OBJECTS) src/exports Makefile
	$(CC) $(CFLAGS) $(LDFLAGS) $(SHARED_FLAGS) -install_name @loader_path/$(DYLIB) \
	    -o $@ $(OBJECTS) $(LIBS)

$(BUILD)/libIOVideoDecode.dylib: $(BUILD)/$(DYLIB)
	ln -sfn $(DYLIB) $@

$(VERSION)/IOVideoDecode: $(OBJECTS) $(HEADERS) Info.plist src/exports Makefile
	$(call framework_layout,$(FRAMEWORK))
	$(CC) $(CFLAGS) $(LDFLAGS) $(SHARED_FLAGS) -install_name "$(INSTALL_NAME)" \
	    -o $@ $(OBJECTS) $(LIBS)

$(BUILD)/iovdinfo: tools/iovdinfo.c examples/red_frame.h $(BUILD)/libIOVideoDecode.dylib
	$(CC) $(FLAGS) $(LDFLAGS) -Iexamples -Wl,-headerpad_max_install_names \
	    $< $(BUILD)/libIOVideoDecode.dylib -o $@

$(BUILD)/decode: examples/red_frame.h
$(BUILD)/%: examples/%.c $(BUILD)/libIOVideoDecode.a
	$(CC) $(FLAGS) $(LDFLAGS) $< $(BUILD)/libIOVideoDecode.a $(LIBS) -o $@

install: framework $(BUILD)/iovdinfo $(BUILD)/libIOVideoDecode.a
	$(INSTALL) -d "$(ROOT)/bin" "$(ROOT)/lib/pkgconfig" "$(ROOT)/include/IOVideoDecode" \
	    "$(DESTDIR)$(FRAMEWORKDIR)" "$(ROOT)/share/doc/iovideodecode"
	$(INSTALL) -m 644 $(HEADERS) "$(ROOT)/include/IOVideoDecode/"
	$(INSTALL) -m 644 $(BUILD)/libIOVideoDecode.a "$(ROOT)/lib/"
	$(INSTALL) -m 755 $(BUILD)/$(DYLIB) "$(ROOT)/lib/"
	$(INSTALL_NAME_TOOL) -id "$(PREFIX)/lib/$(DYLIB)" "$(ROOT)/lib/$(DYLIB)"
	ln -sfn $(DYLIB) "$(ROOT)/lib/libIOVideoDecode.dylib"
	$(INSTALL) -m 755 $(BUILD)/iovdinfo "$(ROOT)/bin/"
	$(INSTALL_NAME_TOOL) -change @loader_path/$(DYLIB) "$(PREFIX)/lib/$(DYLIB)" "$(ROOT)/bin/iovdinfo"
	$(call framework_layout,$(INSTALLED_FRAMEWORK))
	$(INSTALL) -m 755 $(VERSION)/IOVideoDecode "$(INSTALLED_FRAMEWORK)/Versions/A/"
	sed -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@VERSION@|$(RELEASE)|g' iovideodecode.pc.in \
	    > "$(BUILD)/iovideodecode.pc"
	$(INSTALL) -m 644 "$(BUILD)/iovideodecode.pc" "$(ROOT)/lib/pkgconfig/"
	$(INSTALL) -m 644 LICENSE ABI.txt "$(ROOT)/share/doc/iovideodecode/"

$(BUILD)/conformance: tests/conformance.c src/client.c src/transport.h $(HEADERS) | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -Isrc tests/conformance.c src/client.c -o $@

test: $(BUILD)/conformance
	$(BUILD)/conformance

check: test examples $(BUILD)/iovdinfo
	$(BUILD)/probe
	$(BUILD)/decode
	$(BUILD)/iovdinfo
	$(BUILD)/iovdinfo --self-test

clean:
	rm -rf build

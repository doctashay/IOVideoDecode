CFLAGS ?= -O2
FLAGS = -std=c99 -Wall -Wextra -Wno-missing-field-initializers -Iinclude $(CPPFLAGS) $(CFLAGS)
BUILD ?= build
FRAMEWORK = $(BUILD)/IOVideoDecode.framework
VERSION = $(FRAMEWORK)/Versions/A
HEADERS = $(wildcard include/IOVideoDecode/*.h)
OBJECTS = $(BUILD)/client.o $(BUILD)/iokit.o
LIBS = -framework IOKit -framework CoreFoundation
INSTALL_NAME ?= @executable_path/../Frameworks/IOVideoDecode.framework/Versions/A/IOVideoDecode

.PHONY: all framework examples test check clean
all: framework examples
framework: $(VERSION)/IOVideoDecode
examples: $(BUILD)/probe $(BUILD)/decode

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: src/%.c src/transport.h $(HEADERS) | $(BUILD)
	$(CC) $(FLAGS) -c $< -o $@

$(BUILD)/libIOVideoDecode.a: $(OBJECTS)
	$(AR) rcs $@ $(OBJECTS)

$(VERSION)/IOVideoDecode: $(OBJECTS) $(HEADERS) Info.plist src/exports
	mkdir -p $(VERSION)/Headers $(VERSION)/Resources
	cp $(HEADERS) $(VERSION)/Headers/
	cp Info.plist $(VERSION)/Resources/
	ln -sfn A $(FRAMEWORK)/Versions/Current
	ln -sfn Versions/Current/Headers $(FRAMEWORK)/Headers
	ln -sfn Versions/Current/Resources $(FRAMEWORK)/Resources
	ln -sfn Versions/Current/IOVideoDecode $(FRAMEWORK)/IOVideoDecode
	$(CC) $(CFLAGS) $(LDFLAGS) -dynamiclib -install_name $(INSTALL_NAME) \
	    -compatibility_version 1 -current_version 1.0 -exported_symbols_list src/exports \
	    -o $@ $(OBJECTS) $(LIBS)

$(BUILD)/%: examples/%.c $(BUILD)/libIOVideoDecode.a
	$(CC) $(FLAGS) $(LDFLAGS) $< $(BUILD)/libIOVideoDecode.a $(LIBS) -o $@

$(BUILD)/conformance: tests/conformance.c src/client.c src/transport.h $(HEADERS) | $(BUILD)
	$(CC) $(FLAGS) $(LDFLAGS) -Isrc tests/conformance.c src/client.c -o $@

test: $(BUILD)/conformance
	$(BUILD)/conformance

check: test examples
	$(BUILD)/probe
	$(BUILD)/decode

clean:
	rm -rf build

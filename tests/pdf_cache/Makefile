# Simple Makefile to build pdf_cache_test against an existing Skia static build.
# Assumes you've already run: ninja -C ../../out/Release libskia.a
# Requires: clang++, pdftoppm (for raster compare step executed by the test itself).

SKIA_ROOT ?= ../..
SKIA_OUT  ?= $(SKIA_ROOT)/out/Release
CXX       ?= clang++
CXXFLAGS  += -std=c++17 -O2 -Wall -Wextra \
             -I$(SKIA_ROOT) -I$(SKIA_ROOT)/include -I$(SKIA_ROOT)/src
# Match release: enable RTTI (Skia release added -frtti), disable debug asserts.
CXXFLAGS  += -frtti -DNDEBUG -DSK_RELEASE=1 -USK_DEBUG -DSK_ALLOW_STATIC_GLOBAL_INITIALIZERS=1

# List static libs explicitly for deterministic link order.
SKIA_LIBS = \
	$(SKIA_OUT)/libskia.a \
	$(SKIA_OUT)/libskresources.a \
	$(SKIA_OUT)/libskottie.a \
	$(SKIA_OUT)/libskparagraph.a \
	$(SKIA_OUT)/libsksg.a \
	$(SKIA_OUT)/libskshaper.a \
	$(SKIA_OUT)/libskunicode_core.a \
	$(SKIA_OUT)/libskunicode_icu.a \
	$(SKIA_OUT)/libharfbuzz.a \
	$(SKIA_OUT)/libfreetype2.a \
	$(SKIA_OUT)/libpng.a \
	$(SKIA_OUT)/libjpeg.a \
	$(SKIA_OUT)/libwebp.a \
	$(SKIA_OUT)/libwebp_sse41.a \
	$(SKIA_OUT)/libzlib.a \
	$(SKIA_OUT)/libicu.a \
	$(SKIA_OUT)/libskcms.a \
	$(SKIA_OUT)/libexpat.a \
	$(SKIA_OUT)/libsvg.a \
	$(SKIA_OUT)/libpathkit.a \
	$(SKIA_OUT)/libpiex.a \
	$(SKIA_OUT)/libdng_sdk.a \
	$(SKIA_OUT)/libcompression_utils_portable.a \
	$(SKIA_OUT)/libwuffs.a \
	$(SKIA_OUT)/libbentleyottmann.a

# macOS system frameworks typically needed by Skia static link.
SYS_LIBS = -framework ApplicationServices -framework CoreGraphics -framework CoreText -framework CoreFoundation -framework Cocoa -framework QuartzCore -framework Metal -framework IOSurface -framework IOKit

LDFLAGS += $(SYS_LIBS)

TARGET = pdf_cache_test
SRCS = pdf_cache_test.cpp
OBJS = $(SRCS:.cpp=.o)

compile_skia:
	@ninja -C $(SKIA_OUT)

all: compile_skia $(TARGET)

$(TARGET): $(OBJS) $(SKIA_LIBS)
	@$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(SKIA_LIBS) $(LDFLAGS) > /dev/null || (echo "compile failed"; exit 1)

clean:
	rm -f $(OBJS) $(TARGET) tmp/cache.pdf tmp/no_cache.pdf tmp/cache.ppm tmp/no_cache.ppm tmp/cache_img.pdf tmp/no_cache_img.pdf tmp/cache_img.ppm tmp/no_cache_img.ppm
	rm -rf tmp

run_tests: clean all
	./$(TARGET)

.PHONY: all clean

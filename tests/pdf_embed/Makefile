# Builds and runs the SkPDF::MakeEmbeddedObjectDrawable end-to-end test.
#
#   ninja -C ../../out/Release skia     # once, to produce the static libs
#   make -C tests/pdf_embed run
#
# Requires PyMuPDF (pip install pymupdf); the test uses mupdf both to build the fragment and
# to render the results.

SKIA_ROOT ?= ../..
SKIA_OUT  ?= $(SKIA_ROOT)/out/Release
CXX       ?= g++
PYTHON    ?= python3

CXXFLAGS += -std=c++17 -O2 -Wall -Wextra -I$(SKIA_ROOT) -DNDEBUG

SKIA_LIBS = \
	$(SKIA_OUT)/libskia.a \
	$(SKIA_OUT)/libfreetype2.a \
	$(SKIA_OUT)/libharfbuzz.a \
	$(SKIA_OUT)/libpng.a \
	$(SKIA_OUT)/libjpeg.a \
	$(SKIA_OUT)/libwebp.a \
	$(SKIA_OUT)/libwebp_sse41.a \
	$(SKIA_OUT)/libzlib.a \
	$(SKIA_OUT)/libskcms.a \
	$(SKIA_OUT)/libexpat.a \
	$(SKIA_OUT)/libwuffs.a \
	$(SKIA_OUT)/libdng_sdk.a \
	$(SKIA_OUT)/libpiex.a

LDFLAGS += -lpthread -ldl -lfontconfig

TARGET = pdf_embed_test
WORKDIR = tmp
SOURCE  = assets/Graphics-wpf.pdf

all: $(TARGET)

$(TARGET): pdf_embed_test.cpp $(SKIA_LIBS)
	$(CXX) $(CXXFLAGS) -o $@ $< $(SKIA_LIBS) $(LDFLAGS)

run: $(TARGET)
	@$(PYTHON) pdf_embed_test.py ./$(TARGET) $(WORKDIR) $(SOURCE)

clean:
	rm -rf $(TARGET) $(WORKDIR)

.PHONY: all run clean

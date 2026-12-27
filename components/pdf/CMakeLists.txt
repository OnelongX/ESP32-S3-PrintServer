idf_component_register(SRCS "objects.c" "doc.c" "filters.c" "inflate.c" "jpeg.c" "stb_image_impl.c"
                       "render.c" "rasterize.c" "pwg.c" "image.c" "font.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES freetype)

# font.c draws glyph outlines through FreeType; the host harness defines this
# itself when it links a native FreeType.
target_compile_definitions(${COMPONENT_LIB} PRIVATE PDF_HAVE_FREETYPE)

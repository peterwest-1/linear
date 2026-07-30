// The single translation unit that instantiates stb. Nothing else belongs here:
// defining the implementation macros in more than one .cpp gives duplicate symbols
// at link time.
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image.h"
#include "stb_image_write.h"

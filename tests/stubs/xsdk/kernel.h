/* The console's kernel as the updater's test needs it: its own file name, which the test changes. */
#pragma once
extern const char *test_image_name;
#define ExLoadedImageName test_image_name

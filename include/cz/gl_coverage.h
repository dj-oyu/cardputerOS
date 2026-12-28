/* Four-sample coverage on multisampled default surfaces. */
#pragma once
#include <cz/types.h>

#define GL_SAMPLE_ALPHA_TO_COVERAGE 0x809E
#define GL_SAMPLE_COVERAGE          0x80A0
#define GL_SAMPLE_COVERAGE_VALUE    0x80AA
#define GL_SAMPLE_COVERAGE_INVERT   0x80AB

void glSampleCoverage(float value, bool invert);

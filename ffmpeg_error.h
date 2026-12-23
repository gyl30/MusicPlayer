#ifndef FFMPEG_ERROR_H
#define FFMPEG_ERROR_H

#include <string>

extern "C"
{
#include <libavutil/error.h>
}

inline std::string ffmpeg_error_string(int error_code)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(error_code, buffer, sizeof(buffer));
    return buffer;
}

#endif

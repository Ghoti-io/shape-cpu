/**
 * @file
 *
 * Shared helpers for the Ghoti.io Shape CPU unit tests.
 *
 * Copyright 2026 by Corey Pennycuff
 */

/**
 * @file
 *
 * A stream that collects what a dump writes into it.
 *
 * `open_memstream` is POSIX 2008 and the Windows C runtime has no counterpart, so there the bytes go to a temporary file (opened in binary, so
 * that no line ending is rewritten) and are read back.
 */

#ifndef GHOTI_IO_GSHCPU_TEST_CAPTURE_H
#define GHOTI_IO_GSHCPU_TEST_CAPTURE_H

#include <cstdio>
#include <cstdlib>
#include <string>

#ifdef _WIN32
#include <ghoti.io/cutil/file.h>
#endif

namespace capture {

/** One capture: write to get(), then finish() closes the stream and returns everything written. */
class Stream {
public:
  Stream() {
#ifdef _WIN32
    if (gcu_file_temp_create(&temp_, nullptr, "gshcpu_capture", nullptr) == GCU_FILE_OK) {
      file_ = gcu_file_temp_stream(&temp_);
    }
#else
    file_ = open_memstream(&buffer_, &size_);
#endif
  }

  Stream(const Stream &) = delete;
  Stream & operator=(const Stream &) = delete;

  ~Stream() {
#ifdef _WIN32
    gcu_file_temp_abort(&temp_);
#else
    if (file_) {
      fclose(file_);
    }
    free(buffer_);
#endif
  }

  FILE * get() const { return file_; }

  std::string finish() {
    std::string text;
    if (!file_) {
      return text;
    }
#ifdef _WIN32
    fflush(file_);
    rewind(file_);
    char chunk[4096];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, file_)) > 0) {
      text.append(chunk, got);
    }
#else
    fclose(file_);
    text.assign(buffer_, size_);
#endif
    file_ = nullptr;
    return text;
  }

private:
  FILE * file_ = nullptr;
#ifdef _WIN32
  GCU_File_Temp temp_{};
#else
  char * buffer_ = nullptr;
  size_t size_ = 0;
#endif
};

} // namespace capture

#endif

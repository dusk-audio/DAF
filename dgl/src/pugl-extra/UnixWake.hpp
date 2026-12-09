// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// Included inside each Unix backend namespace by the Pugl unity build.

static int
puglPollTimeoutMs(const double seconds)
{
  if (seconds < 0.0) {
    return -1;
  }

  return seconds < INT_MAX / 1000.0 ? (int)ceil(seconds * 1000.0) : INT_MAX;
}

static bool
puglCreateWakePipe(int fds[2])
{
#ifdef __linux__
  return pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0;
#else
  if (pipe(fds) != 0) {
    return false;
  }

  for (unsigned i = 0; i < 2; ++i) {
    if (fcntl(fds[i], F_SETFD, FD_CLOEXEC) == -1 ||
        fcntl(fds[i], F_SETFL, O_NONBLOCK) == -1) {
      close(fds[0]);
      close(fds[1]);
      return false;
    }
  }

  return true;
#endif
}

static bool
puglSignalWakePipe(const int fd) noexcept
{
  const char byte = 0;
  ssize_t    result;
  do {
    result = write(fd, &byte, 1);
  } while (result == -1 && errno == EINTR);

  // A full pipe is already readable and will wake the loop.
  return result == 1 || (result == -1 && errno == EAGAIN);
}

static bool
puglDrainWakePipe(const int fd)
{
  char    buffer[4096];
  ssize_t result;
  do {
    result = read(fd, buffer, sizeof(buffer));
  } while (result == -1 && errno == EINTR);

  return result > 0;
}

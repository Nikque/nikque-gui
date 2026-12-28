#pragma once

#include "../platform.h"
#include "../ini.h"
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <unistd.h>

namespace ng {

// 同じ場所の一時名で錠を取り、既存の名前を上書きせずに公開する。
// ハードリンク非対応の保存先では、呼び出し側が従来の排他作成を試す。
inline int lock_before_publish(const std::string &name)
{
	auto tmp = name + ".XXXXXX";
	const int fd = ::mkstemp(tmp.data());
	if (fd < 0) return -1;
	const bool published = ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 &&
	                       ::flock(fd, LOCK_EX | LOCK_NB) == 0 && ::link(tmp.c_str(), name.c_str()) == 0;
	const int error = errno;
	delete_file(widen(tmp));
	if (published) return fd;
	::close(fd);
	errno = error;
	return -1;
}

}  // namespace ng

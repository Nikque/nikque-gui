#pragma once

#include "../platform.h"
#include "../ini.h"
#include <cerrno>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <unistd.h>

namespace ng {

// 同じ場所の一時名で錠を取り、既存の名前を上書きせずに公開する。
// ハードリンク非対応の保存先では、呼び出し側が従来の排他作成を試す。
inline int lock_before_publish(const std::string &name)
{
	const std::string prefix = name + ".tmp" + std::to_string(::getpid());
	std::string tmp;
	int fd = -1;
	for (unsigned i = 0; ; ++i) {
		tmp = i ? prefix + "-" + std::to_string(i) : prefix;
		const std::wstring wtmp = widen(tmp);
		if (narrow(wtmp) != tmp || !WriteGuard::allows(wtmp)) {
			errno = EACCES;
			return -1;
		}
		fd = ::open(tmp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
		if (fd >= 0) break;
		if (i == 99 || errno != EEXIST) return -1;
	}
	const bool published = ::flock(fd, LOCK_EX | LOCK_NB) == 0 && ::link(tmp.c_str(), name.c_str()) == 0;
	const int error = errno;
	delete_file(widen(tmp));
	if (published) return fd;
	::close(fd);
	errno = error;
	return -1;
}

}  // namespace ng

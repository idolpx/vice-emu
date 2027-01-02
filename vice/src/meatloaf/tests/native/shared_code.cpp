/* Stands for a file of the firmware that uses std::mutex. CMakeLists.txt
   compiles it with ml_std_mutex.h included first. */

#include <mutex>
#include <type_traits>

#include "tasks.h"

static std::mutex m;

bool sharedMutexIsOurs() { return std::is_same<std::mutex, mlMutex>::value; }

void sharedLocked(void (*inside)(void *), void *arg)
{
    std::lock_guard<std::mutex> guard(m);
    inside(arg);
}

/*
 * Copyright (C) 2026 The Coral Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef CORAL_AUDIO_COMMON_SCOPED_LOCK_RELEASE_H
#define CORAL_AUDIO_COMMON_SCOPED_LOCK_RELEASE_H

namespace coral {

/**
 * Temporarily releases a lock-owning guard and re-acquires it when the scope ends.
 *
 * This is the RAII form of the `lock.unlock(); ...; lock.lock();` handoff used around
 * application callbacks, error reporting and short sleeps on the platform audio streams.
 * The guard must not outlive the lock it names, and it must be destroyed on the thread that
 * constructed it because the original guard is re-acquired by its destructor.
 */
template<typename Lock>
class ScopedLockRelease final {
public:
  explicit ScopedLockRelease(Lock& lock) noexcept
    : mLock(&lock) {
    if (mLock->owns_lock()) {
      mLock->unlock();
      mReleased = true;
    }
  }

  ~ScopedLockRelease() noexcept {
    if (mReleased) {
      mLock->lock();
    }
  }

  ScopedLockRelease(const ScopedLockRelease&) = delete;
  ScopedLockRelease& operator=(const ScopedLockRelease&) = delete;
  ScopedLockRelease(ScopedLockRelease&&) = delete;
  ScopedLockRelease& operator=(ScopedLockRelease&&) = delete;

private:
  Lock* mLock;
  bool mReleased = false;
};

} // namespace coral

#endif // CORAL_AUDIO_COMMON_SCOPED_LOCK_RELEASE_H

#pragma once
#include <atomic>
#include <stdexcept>

namespace Kans
{
    // Synchronous work inherits the calling job. Parallel rows capture its flag explicitly.
    class WorkCancellation
    {
    public:
        explicit WorkCancellation(const std::atomic<bool>& flag) : Previous(Current) { Current = &flag; }
        ~WorkCancellation() { Current = Previous; }
        static const std::atomic<bool>* Flag() { return Current; }
        static void                     Check()
        {
            if (Current && Current->load())
                throw std::runtime_error("Export cancelled");
        }

    private:
        inline static thread_local const std::atomic<bool>* Current = nullptr;
        const std::atomic<bool>*                            Previous;
    };
} // namespace Kans

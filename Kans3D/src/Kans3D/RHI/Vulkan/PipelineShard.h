#pragma once
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace Kans::RenderHardware
{
    // Publish a ticket for a single key. Neither driver work nor a wait for a
    // duplicate request holds the lock needed by an unrelated ready draw.
    template<class T>
    class PipelineShard
    {
        using Value = std::shared_ptr<T>;
        std::mutex                                                 Mutex;
        std::unordered_map<std::string, std::weak_ptr<T>>          Ready;
        std::unordered_map<std::string, std::shared_future<Value>> Pending;

    public:
        Value Find(const std::string& key)
        {
            std::lock_guard lock(Mutex);
            auto found = Ready.find(key);
            return found == Ready.end() ? Value {} : found->second.lock();
        }

        template<class Create>
        Value Get(const std::string& key, Create create, bool* hit = nullptr)
        {
            std::unique_lock lock(Mutex);
            if (auto found = Ready.find(key); found != Ready.end())
                if (auto value = found->second.lock())
                {
                    if (hit)
                        *hit = true;
                    return value;
                }
            if (auto found = Pending.find(key); found != Pending.end())
            {
                auto ticket = found->second;
                lock.unlock();
                if (hit)
                    *hit = true;
                return ticket.get();
            }
            std::promise<Value> result;
            Pending.emplace(key, result.get_future().share());
            lock.unlock();
            try
            {
                auto value = create();
                lock.lock();
                for (auto it = Ready.begin(); it != Ready.end();)
                    if (it->second.expired())
                        it = Ready.erase(it);
                    else
                        ++it;
                Ready[key] = value;
                Pending.erase(key);
                result.set_value(value);
                return value;
            }
            catch (...)
            {
                if (!lock.owns_lock())
                    lock.lock();
                Pending.erase(key);
                result.set_exception(std::current_exception());
                throw;
            }
        }
    };
} // namespace Kans::RenderHardware

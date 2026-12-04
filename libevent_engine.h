#ifndef GRPC_LIBEVENT_ENGINE_H
#define GRPC_LIBEVENT_ENGINE_H

#include <event2/event.h>

#include <grpc/event_engine/event_engine.h>

/**
 * @file libevent_engine.h
 * @brief Provides an interface for integrating libevent with gRPC's event engine.
 * @note This is an extremely stripped down public API. The main purpose of this 
 * is to provide a reference implementation and provide a simple entry point to 
 * bridge libevent and gRPC. Most of the underlying implementation is subject to 
 * refactoring, so I am exposing the most "stable" part.
 */
namespace libevent_engine
{
    /**
     * @brief Executor interface for scheduling tasks.
     */
    struct Executor
    {
        virtual ~Executor() = default;
        
        /**
         * @brief Schedules an invocable for execution.
         * @param invocable The invocable to be executed.
         * @note This will be moved into the queue, taking full ownership.
         */
        virtual void Execute(absl::AnyInvocable<void()> invocable) = 0;
        
        /**
         * @brief Schedules a closure for execution.
         * @param closure The closure to be executed.
         * @note This will be shallow copied into the queue, as gRPC closures 
         * are usually owned elsewehere.
         */
        virtual void Execute(grpc_event_engine::experimental::EventEngine::Closure *closure) = 0;
    };

    /**
     * @brief Creates an executor with the specified number of threads.
     * @param num_threads Number of threads to use. If 0, a default value is chosen.
     * @return A shared pointer to the created executor.
     * @note This is just a single queue thread pool with a mutex. It will probably 
     * work just fine, but you will probably want to use the threads for other tasks 
     * as well, so consider reimplementing this basic idea with a more accessible 
     * interface. If enough people have to do this, I will consider exposing this 
     * in the top level header.
     */
    std::shared_ptr<Executor> CreateExecutor(size_t num_threads = 0);

    /**
     * @brief Creates an event engine using the specified event base and executor.
     * @param base The libevent event base to use.
     * @param executor The executor for scheduling tasks.
     * @return A shared pointer to the created event engine.
     * @note The event engine will not take ownership of the event base. Please free it 
     * when you are done.
     */
    std::shared_ptr<::grpc_event_engine::experimental::EventEngine> CreateEventEngine(struct event_base *base, const std::shared_ptr<Executor>& executor);
}

#endif // GRPC_LIBEVENT_ENGINE_H
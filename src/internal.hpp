/*
 * Copyright 2026 John R Patek Sr
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef INTERNAL_HPP
#define INTERNAL_HPP

#include <libevent_engine.h>

#include <event2/listener.h>

namespace libevent_engine
{
    using IEventEngine = grpc_event_engine::experimental::EventEngine;
    using IListener = grpc_event_engine::experimental::EventEngine::Listener;
    using IDNSResolver = grpc_event_engine::experimental::EventEngine::DNSResolver;
    using IEndpoint = grpc_event_engine::experimental::EventEngine::Endpoint;

    using AcceptCallback = grpc_event_engine::experimental::EventEngine::Listener::AcceptCallback;
    using OnConnectCallback = grpc_event_engine::experimental::EventEngine::OnConnectCallback;
    using ResolvedAddress = grpc_event_engine::experimental::EventEngine::ResolvedAddress;

    using ConnectionHandle = grpc_event_engine::experimental::EventEngine::ConnectionHandle;
    using TaskHandle = grpc_event_engine::experimental::EventEngine::TaskHandle;
    using Duration = grpc_event_engine::experimental::EventEngine::Duration;

    using Closure = grpc_event_engine::experimental::EventEngine::Closure;
    using EndpointConfig = grpc_event_engine::experimental::EndpointConfig;
    using MemoryAllocator = grpc_event_engine::experimental::MemoryAllocator;
    using MemoryAllocatorFactory = grpc_event_engine::experimental::MemoryAllocatorFactory;
    using SliceBuffer = grpc_event_engine::experimental::SliceBuffer;
    using ReadArgs = grpc_event_engine::experimental::EventEngine::Endpoint::ReadArgs;
    using WriteArgs = grpc_event_engine::experimental::EventEngine::Endpoint::WriteArgs;
    using TelemetryInfo = grpc_event_engine::experimental::EventEngine::Endpoint::TelemetryInfo;

    std::unique_ptr<IListener> NewListener(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor,
        AcceptCallback on_accept,
        absl::AnyInvocable<void(absl::Status)> on_shutdown,
        std::unique_ptr<MemoryAllocatorFactory> memory_allocator_factory);

    std::unique_ptr<IDNSResolver> NewDNSResolver(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor);

    std::unique_ptr<IEndpoint> ConnectEndpoint(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor,
        intptr_t fd,
        MemoryAllocator memory_allocator);

    std::unique_ptr<IEndpoint> AcceptEndpoint(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor,
        intptr_t fd,
        MemoryAllocatorFactory* memory_allocator_factory);

    /**
     * @brief Interface for creating and managing timed tasks.
     * @note There is probably a better way to do this, but this 
     * is not in the public API, so who cares?
     */
    struct ITimer
    {
        virtual ~ITimer() = default;
        virtual ConnectionHandle StartConnect(OnConnectCallback on_connect,
                                   const ResolvedAddress& addr,
                                   MemoryAllocator memory_allocator,
                                   Duration timeout) = 0;
        virtual TaskHandle StartClosure(Closure *closure, Duration timeout) = 0;
        virtual TaskHandle StartClosure(absl::AnyInvocable<void()> closure, Duration timeout) = 0;
        virtual bool Cancel(intptr_t handle[2]) = 0;
    };

    std::unique_ptr<ITimer> NewTimer(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor);

    struct IAsyncChannelFactory
    {
        virtual void CreateChannel(EventEngine::OnChannelCreated on_channel_created,
            const ::grpc::string& target,
            const std::shared_ptr<::grpc::ChannelCredentials> &creds,
            const ::grpc::ChannelArguments& args) = 0;
    };

    std::unique_ptr<IAsyncChannelFactory> NewAsyncChannelFactory(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor);
}

#endif // INTERNAL_HPP
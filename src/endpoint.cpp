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

#include <internal.hpp>

#include <event2/buffer.h>
#include <event2/bufferevent.h>

/**
 * TODO: The Endpoint class uses bufferevent, which is probably good 
 * enough for most cases, but it does not have any hooks to use the 
 * gRPC memory allocator. Although it handles a lot of the tedious 
 * buffering logic required to read and write slice buffers, there 
 * is probably a way to do it with raw descriptors that reduces the 
 * amount of copying and allows us to keep track of the memory usage.
 */

namespace libevent_engine
{
    class IOCompletion : public Closure
    {
    public:
        IOCompletion(std::shared_ptr<Executor> executor)
            : executor_(executor)
        {
        }

        void Reset(absl::AnyInvocable<void(absl::Status)> &&callback)
        {
            callback_ = std::move(callback);
        }

        void Notify(absl::Status status)
        {
            status_ = status;
            executor_->Execute(this);
        }

        void Run() override
        {
            callback_(status_);
        }

    private:
        absl::AnyInvocable<void(absl::Status)> callback_;
        absl::Status status_;
        std::shared_ptr<Executor> executor_;
    };

    class Endpoint : public IEndpoint
    {
    public:
        Endpoint(struct event_base *base, std::shared_ptr<Executor> executor,
                 MemoryAllocator&& allocator, intptr_t fd)
            : allocator_(std::move(allocator))
        {
            bev_.reset(bufferevent_socket_new(base, fd, BEV_OPT_CLOSE_ON_FREE));
            bufferevent_setcb(bev_.get(), &Endpoint::ReadCallback, &Endpoint::WriteCallback, &Endpoint::EventCallback, this);
            read_completion_ = allocator_.MakeUnique<IOCompletion>(executor);
            write_completion_ = allocator_.MakeUnique<IOCompletion>(executor);
            GetSocketAddress(fd);
        }

        ~Endpoint() override = default;

        bool Read(absl::AnyInvocable<void(absl::Status)> on_read,
                  SliceBuffer *buffer, ReadArgs args) override
        {
            bool result(false);
            bufferevent_lock(bev_.get());
            struct evbuffer *input = bufferevent_get_input(bev_.get());
            const size_t current_length = evbuffer_get_length(input);
            if (current_length >= args.read_hint_bytes())
            {
                grpc_slice slice = allocator_.MakeSlice(current_length);
                evbuffer_remove(input, GRPC_SLICE_START_PTR(slice), current_length);
                grpc_slice_buffer_add(buffer->c_slice_buffer(), slice);
                result = true;
            }
            else
            {
                read_buffer_ = buffer;
                read_completion_->Reset(std::move(on_read));
                bufferevent_setwatermark(bev_.get(), EV_READ, args.read_hint_bytes(), 0);
                bufferevent_enable(bev_.get(), EV_READ);
            }
            bufferevent_unlock(bev_.get());
            return result;
        }

        bool Write(absl::AnyInvocable<void(absl::Status)> on_writable,
                   SliceBuffer *data, WriteArgs args)
        {
            bool result(false);
            bufferevent_lock(bev_.get());
            write_buffer_.reset(evbuffer_new());
            for (size_t i = 0; i < data->c_slice_buffer()->count; ++i)
            {
                const grpc_slice &slice = data->c_slice_buffer()->slices[i];
                evbuffer_add_reference(write_buffer_.get(), GRPC_SLICE_START_PTR(slice), GRPC_SLICE_LENGTH(slice), nullptr, nullptr);
            }
            intptr_t fd = bufferevent_getfd(bev_.get());
            evbuffer_write_atmost(write_buffer_.get(), fd, args.max_frame_size());
            if (evbuffer_get_length(write_buffer_.get()) > 0)
            {
                write_completion_->Reset(std::move(on_writable));
                bufferevent_write_buffer(bev_.get(), write_buffer_.get());
                bufferevent_enable(bev_.get(), EV_WRITE);
            }
            else
            {
                result = true;
            }
            bufferevent_unlock(bev_.get());
            return result;
        }

        const ResolvedAddress &GetPeerAddress() const override { return peer_addr_; }
        const ResolvedAddress &GetLocalAddress() const override { return local_addr_; }
        std::shared_ptr<TelemetryInfo> GetTelemetryInfo() const override { return nullptr; }

    private:
        static void ReadCallback(struct bufferevent *bev, void *ctx)
        {
            bufferevent_lock(bev);
            bufferevent_disable(bev, EV_READ);
            Endpoint *self = static_cast<Endpoint *>(ctx);
            struct evbuffer *input = bufferevent_get_input(bev);
            const size_t current_length = evbuffer_get_length(input);
            grpc_slice slice = self->allocator_.MakeSlice(current_length);
            evbuffer_remove(input, GRPC_SLICE_START_PTR(slice), current_length);
            grpc_slice_buffer_add(self->read_buffer_->c_slice_buffer(), slice);
            self->read_completion_->Notify(absl::OkStatus());
            bufferevent_unlock(bev);
        }

        static void WriteCallback(struct bufferevent *bev, void *ctx)
        {
            bufferevent_lock(bev);
            bufferevent_disable(bev, EV_WRITE);
            Endpoint *self = static_cast<Endpoint *>(ctx);
            self->write_completion_->Notify(absl::OkStatus());
            bufferevent_unlock(bev);
        }

        static void EventCallback(struct bufferevent *bev, short events, void *ctx)
        {
            Endpoint *self = static_cast<Endpoint *>(ctx);
            if (events & BEV_EVENT_READING)
                self->read_completion_->Notify(absl::InternalError("Read error occurred"));
            if (events & BEV_EVENT_WRITING)
                self->write_completion_->Notify(absl::InternalError("Write error occurred"));
        }

        void GetSocketAddress(evutil_socket_t fd)
        {
            struct sockaddr_storage local_addr;
            struct sockaddr_storage peer_addr;
            ev_socklen_t local_addr_len = sizeof(local_addr);
            ev_socklen_t peer_addr_len = sizeof(peer_addr);
            if (getsockname(fd, reinterpret_cast<struct sockaddr *>(&local_addr), &local_addr_len) == 0)
            {
                local_addr_ = ResolvedAddress(reinterpret_cast<struct sockaddr *>(&local_addr), local_addr_len);
            }
            if (getpeername(fd, reinterpret_cast<struct sockaddr *>(&peer_addr), &peer_addr_len) == 0)
            {
                peer_addr_ = ResolvedAddress(reinterpret_cast<struct sockaddr *>(&peer_addr), peer_addr_len);
            }
        }

        MemoryAllocator allocator_;
        std::unique_ptr<struct bufferevent, decltype(&bufferevent_free)> bev_{nullptr, &bufferevent_free};
        
        SliceBuffer *read_buffer_ = nullptr;
        std::unique_ptr<struct evbuffer, decltype(&evbuffer_free)> write_buffer_{nullptr, &evbuffer_free};
        
        std::unique_ptr<IOCompletion> read_completion_;
        std::unique_ptr<IOCompletion> write_completion_;
        
        ResolvedAddress peer_addr_;
        ResolvedAddress local_addr_;
    };

    std::unique_ptr<IEndpoint> ConnectEndpoint(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor,
        intptr_t fd,
        MemoryAllocator memory_allocator)
    {
        return memory_allocator.MakeUnique<Endpoint>(base, executor, std::move(memory_allocator), fd);
    }

    std::unique_ptr<IEndpoint> AcceptEndpoint(
        struct event_base *base,
        const std::shared_ptr<Executor> &executor,
        intptr_t fd,
        MemoryAllocatorFactory *memory_allocator_factory)
    {
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
        const std::string allocator_name = "endpoint-" + std::to_string(now.time_since_epoch().count());
        MemoryAllocator memory_allocator = memory_allocator_factory->CreateMemoryAllocator(allocator_name);
        return memory_allocator.MakeUnique<Endpoint>(base, executor, std::move(memory_allocator), fd);
    }
}
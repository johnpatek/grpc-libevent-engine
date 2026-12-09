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

#include <service.grpc.pb.h>

#include <grpcpp/grpcpp.h>

#include <libevent_engine.h>

#include <event2/event.h>
#include <event2/thread.h>

#include <csignal>

class GreeterServiceImpl final : public example::Greeter::Service
{
    grpc::Status SayHello(grpc::ServerContext* /*context*/, const example::HelloRequest* request, example::HelloReply* reply) override
    {
        reply->set_message("Hello " + request->name());
        return grpc::Status::OK;
    }
};

/**
 * This should be refactored to use the libevent evsignal interface
 */
static std::unique_ptr<struct event_base, decltype(&event_base_free)> g_base{nullptr, &event_base_free};
static void signal_callback(int /*signum*/)
{
    event_base_loopbreak(g_base.get());
}

int main()
{
    GreeterServiceImpl service;
    evthread_use_pthreads();
    g_base.reset(event_base_new());
    
    grpc::ServerBuilder builder;
    builder.SetEventEngine(libevent_engine::CreateEventEngine(g_base.get(), 
        libevent_engine::CreateExecutor()));
    builder.RegisterService(&service);
    builder.AddListeningPort("0.0.0.0:50051", grpc::InsecureServerCredentials());
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();

    signal(SIGINT, signal_callback);
    signal(SIGTERM, signal_callback);
    event_base_dispatch(g_base.get());
    server->Shutdown();
    libevent_global_shutdown();
    return 0;
}
#include <service.grpc.pb.h>

#include <grpcpp/grpcpp.h>

#include <libevent_engine.h>

#include <event2/event.h>
#include <event2/thread.h>

#include <csignal>

class GreeterServiceImpl final : public example::Greeter::Service
{
    grpc::Status SayHello(grpc::ServerContext* context, const example::HelloRequest* request, example::HelloReply* reply) override
    {
        reply->set_message("Hello " + request->name());
        return grpc::Status::OK;
    }
};

/**
 * This should be refactored to use the libevent evsignal interface
 */
static std::unique_ptr<struct event_base, decltype(&event_base_free)> g_base{nullptr, &event_base_free};
static void signal_callback(int signum)
{
    event_base_loopbreak(g_base.get());
}

int main(int argc, char** argv)
{
    GreeterServiceImpl service;
    evthread_use_pthreads();
    g_base.reset(event_base_new());
    grpc_event_engine::experimental::SetDefaultEventEngine(
        libevent_engine::CreateEventEngine(g_base.get(), 
        libevent_engine::CreateExecutor()));

    grpc::ServerBuilder builder;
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
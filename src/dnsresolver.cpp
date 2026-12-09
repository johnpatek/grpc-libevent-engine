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

#include <ares.h>
#include <event2/event.h>
#include <thread>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "grpc/event_engine/event_engine.h"

/**
 * TODO: There is a fundamental limitation in using the event loop to 
 * control DNS resolution. The server and client both need to have a 
 * running event loop to perform basic listen/connect operations as they 
 * all rely on the DNS resolver. Libevent typically allows listen/connect 
 * before an event loop has started, so this creates a weird chicken/egg 
 * situation. For this reason, the resolver implementation does not actually 
 * use the event loop. There are two possible approaches to fix this:
 *
 * 1. Commit to not using the event loop and optimize the resolver to have 
 * extremely low overhead.
 * 2. Redesign the resolver to somehow use libevent.
 * 
 * This is not an urgen problem, as the resolver is not a frequently used 
 * component, as clients will reuse channel connections, and servers will 
 * not perform resolution after their initial binding.
 */
namespace libevent_engine
{
    // ---------------------------------------------------------------------------
    // Helpers
    // ---------------------------------------------------------------------------

    void EnsureAresInit()
    {
        static std::atomic<bool> called{false};
        if (!called.exchange(true))
        {
            ares_library_init(ARES_LIB_INIT_ALL);
        }
    }

    absl::Status StatusFromAres(int code, absl::string_view what,
                                absl::string_view name)
    {
        std::string msg =
            absl::StrCat(what, " for \"", name, "\" failed: ", ares_strerror(code));
        switch (code)
        {
        case ARES_ENOTFOUND:
        case ARES_ENODATA:
            return absl::NotFoundError(msg);
        case ARES_ECANCELLED:
        case ARES_EDESTRUCTION:
            return absl::CancelledError(msg);
        case ARES_ETIMEOUT:
            return absl::DeadlineExceededError(msg);
        case ARES_EBADNAME:
        case ARES_EBADQUERY:
        case ARES_EBADFAMILY:
            return absl::InvalidArgumentError(msg);
        case ARES_ECONNREFUSED:
        case ARES_ENOTINITIALIZED:
            return absl::UnavailableError(msg);
        case ARES_ENOMEM:
            return absl::ResourceExhaustedError(msg);
        default:
            return absl::UnknownError(msg);
        }
    }

    // Splits "host", "host:port", "[v6]" and "[v6]:port". A bare IPv6 literal
    // (several colons, no brackets) is treated as host only.
    bool SplitHostPort(absl::string_view in, std::string *host,
                       std::string *port)
    {
        host->clear();
        port->clear();
        if (in.empty())
            return false;
        if (in.front() == '[')
        {
            size_t close = in.find(']');
            if (close == absl::string_view::npos)
                return false;
            *host = std::string(in.substr(1, close - 1));
            absl::string_view rest = in.substr(close + 1);
            if (!rest.empty())
            {
                if (rest.front() != ':')
                    return false;
                *port = std::string(rest.substr(1));
            }
            return !host->empty();
        }
        size_t colon = in.find(':');
        if (colon == absl::string_view::npos)
        {
            *host = std::string(in);
        }
        else if (in.find(':', colon + 1) != absl::string_view::npos)
        {
            *host = std::string(in);
        }
        else
        {
            *host = std::string(in.substr(0, colon));
            *port = std::string(in.substr(colon + 1));
        }
        return !host->empty();
    }

    // Numeric or named service -> numeric port string.
    absl::StatusOr<std::string> ResolvePort(const std::string &port)
    {
        if (port.empty())
            return absl::InvalidArgumentError("no port specified");
        uint32_t n;
        if (absl::SimpleAtoi(port, &n))
        {
            if (n > 65535)
            {
                return absl::InvalidArgumentError(absl::StrCat("bad port: ", port));
            }
            return port;
        }
        servent *se = getservbyname(port.c_str(), nullptr);
        if (se == nullptr)
        {
            return absl::InvalidArgumentError(absl::StrCat("unknown service: ", port));
        }
        return std::to_string(ntohs(static_cast<uint16_t>(se->s_port)));
    }

    template <typename Callback, typename Result>
    void Deliver(const std::shared_ptr<Executor> &executor, Callback cb, Result result)
    {
        executor->Execute([cb = std::move(cb), result = std::move(result)]() mutable
                          { cb(std::move(result)); });
    }

    // ---------------------------------------------------------------------------
    // Per-request state; ownership passes to the c-ares completion callback.
    // ---------------------------------------------------------------------------

    struct HostRequest
    {
        std::shared_ptr<Executor> executor;
        IDNSResolver::LookupHostnameCallback cb;
        std::string name;
    };
    struct SrvRequest
    {
        std::shared_ptr<Executor> executor;
        IDNSResolver::LookupSRVCallback cb;
        std::string name;
    };
    struct TxtRequest
    {
        std::shared_ptr<Executor> executor;
        IDNSResolver::LookupTXTCallback cb;
        std::string name;
    };

    void OnAddrInfo(void *arg, int status, int /*timeouts*/,
                    ares_addrinfo *result)
    {
        std::unique_ptr<HostRequest> req(static_cast<HostRequest *>(arg));
        using Out = absl::StatusOr<std::vector<IEventEngine::ResolvedAddress>>;
        if (status != ARES_SUCCESS)
        {
            if (result != nullptr)
                ares_freeaddrinfo(result);
            Deliver(req->executor, std::move(req->cb),
                    Out(StatusFromAres(status, "hostname lookup", req->name)));
            return;
        }
        std::vector<IEventEngine::ResolvedAddress> addrs;
        for (ares_addrinfo_node *n = result->nodes; n != nullptr; n = n->ai_next)
        {
            if (n->ai_addr == nullptr)
                continue;
            addrs.emplace_back(n->ai_addr, static_cast<socklen_t>(n->ai_addrlen));
        }
        ares_freeaddrinfo(result);
        if (addrs.empty())
        {
            Deliver(req->executor, std::move(req->cb),
                    Out(absl::NotFoundError(
                        absl::StrCat("no addresses found for \"", req->name, "\""))));
            return;
        }
        Deliver(req->executor, std::move(req->cb), Out(std::move(addrs)));
    }

    void OnSrv(void *arg, int status, int /*timeouts*/, unsigned char *abuf,
               int alen)
    {
        std::unique_ptr<SrvRequest> req(static_cast<SrvRequest *>(arg));
        using Out = absl::StatusOr<std::vector<IDNSResolver::SRVRecord>>;
        if (status != ARES_SUCCESS)
        {
            Deliver(req->executor, std::move(req->cb),
                    Out(StatusFromAres(status, "SRV lookup", req->name)));
            return;
        }
        ares_srv_reply *reply = nullptr;
        int rc = ares_parse_srv_reply(abuf, alen, &reply);
        if (rc != ARES_SUCCESS)
        {
            Deliver(req->executor, std::move(req->cb),
                    Out(StatusFromAres(rc, "SRV parse", req->name)));
            return;
        }
        std::vector<IDNSResolver::SRVRecord> records;
        for (ares_srv_reply *r = reply; r != nullptr; r = r->next)
        {
            IDNSResolver::SRVRecord rec;
            rec.host = r->host != nullptr ? r->host : "";
            rec.port = r->port;
            rec.priority = r->priority;
            rec.weight = r->weight;
            records.push_back(std::move(rec));
        }
        ares_free_data(reply);
        if (records.empty())
        {
            Deliver(req->executor, std::move(req->cb),
                    Out(absl::NotFoundError(
                        absl::StrCat("no SRV records for \"", req->name, "\""))));
            return;
        }
        Deliver(req->executor, std::move(req->cb), Out(std::move(records)));
    }

    void OnTxt(void *arg, int status, int /*timeouts*/, unsigned char *abuf,
               int alen)
    {
        std::unique_ptr<TxtRequest> req(static_cast<TxtRequest *>(arg));
        using Out = absl::StatusOr<std::vector<std::string>>;
        if (status != ARES_SUCCESS)
        {
            Deliver(req->executor, std::move(req->cb),
                    Out(StatusFromAres(status, "TXT lookup", req->name)));
            return;
        }
        ares_txt_ext *reply = nullptr;
        int rc = ares_parse_txt_reply_ext(abuf, alen, &reply);
        if (rc != ARES_SUCCESS)
        {
            Deliver(req->executor, std::move(req->cb),
                    Out(StatusFromAres(rc, "TXT parse", req->name)));
            return;
        }
        // c-ares splits a record into its character-strings; record_start marks the
        // first piece of each record, so rejoin the continuation pieces.
        std::vector<std::string> records;
        for (ares_txt_ext *r = reply; r != nullptr; r = r->next)
        {
            std::string piece(reinterpret_cast<const char *>(r->txt), r->length);
            if (r->record_start || records.empty())
            {
                records.push_back(std::move(piece));
            }
            else
            {
                records.back() += piece;
            }
        }
        ares_free_data(reply);
        if (records.empty())
        {
            Deliver(req->executor, std::move(req->cb),
                    Out(absl::NotFoundError(
                        absl::StrCat("no TXT records for \"", req->name, "\""))));
            return;
        }
        Deliver(req->executor, std::move(req->cb), Out(std::move(records)));
    }

    // ---------------------------------------------------------------------------
    // The resolver
    // ---------------------------------------------------------------------------

    class LibeventAresResolver final : public IDNSResolver
    {
    public:
        LibeventAresResolver(event_base *base, std::shared_ptr<Executor> executor)
            : base_(base), executor_(std::move(executor))
        {
        }

        ~LibeventAresResolver() override
        {
            // Cancels pending queries (completion callbacks fire with EDESTRUCTION and
            // are delivered as CANCELLED by the executor). c-ares also
            // reports each socket closing through SockStateCb, which frees its events.
            if (channel_ != nullptr)
                ares_destroy(channel_);
            for (auto &kv : fds_)
            {
                if (kv.second.read_ev)
                    event_free(kv.second.read_ev);
                if (kv.second.write_ev)
                    event_free(kv.second.write_ev);
            }
            fds_.clear();
            if (timer_ev_ != nullptr)
                event_free(timer_ev_);
        }

        bool Init()
        {
            EnsureAresInit();
            ares_options opts{};
            opts.sock_state_cb = &LibeventAresResolver::SockStateCb;
            opts.sock_state_cb_data = this;
            if (ares_init_options(&channel_, &opts, ARES_OPT_SOCK_STATE_CB) !=
                ARES_SUCCESS)
            {
                channel_ = nullptr;
                return false;
            }
            timer_ev_ = evtimer_new(base_, &LibeventAresResolver::OnTimer, this);
            return timer_ev_ != nullptr;
        }

        void LookupHostname(LookupHostnameCallback on_resolve,
                            absl::string_view name,
                            absl::string_view default_port) override
        {
            using Out = absl::StatusOr<std::vector<IEventEngine::ResolvedAddress>>;
            std::string host, port;
            if (!SplitHostPort(name, &host, &port))
            {
                Deliver(executor_, std::move(on_resolve),
                        Out(absl::InvalidArgumentError(
                            absl::StrCat("unparseable name: \"", name, "\""))));
                return;
            }
            if (port.empty())
                port = std::string(default_port);
            absl::StatusOr<std::string> numeric_port = ResolvePort(port);
            if (!numeric_port.ok())
            {
                Deliver(executor_, std::move(on_resolve), Out(numeric_port.status()));
                return;
            }
            ares_addrinfo_hints hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            std::string host_copy = host; // req may be freed inside the call
            auto *req = new HostRequest{executor_, std::move(on_resolve), std::move(host)};
            ares_getaddrinfo(channel_, host_copy.c_str(), numeric_port->c_str(),
                             &hints, &OnAddrInfo, req);
            RearmTimer();
        }

        void LookupSRV(LookupSRVCallback on_resolve,
                       absl::string_view name) override
        {
            std::string n(name);
            auto *req = new SrvRequest{executor_, std::move(on_resolve), n};
            ares_query(channel_, n.c_str(), /*ns_c_in=*/1, /*ns_t_srv=*/33, &OnSrv,
                       req);
            RearmTimer();
        }

        void LookupTXT(LookupTXTCallback on_resolve,
                       absl::string_view name) override
        {
            std::string n(name);
            auto *req = new TxtRequest{executor_, std::move(on_resolve), n};
            ares_query(channel_, n.c_str(), /*ns_c_in=*/1, /*ns_t_txt=*/16, &OnTxt,
                       req);
            RearmTimer();
        }

    private:
        struct FdCtx
        {
            LibeventAresResolver *self;
            ares_socket_t fd;
        };
        struct FdEntry
        {
            event *read_ev = nullptr;
            event *write_ev = nullptr;
            std::unique_ptr<FdCtx> read_ctx;
            std::unique_ptr<FdCtx> write_ctx;
        };

        // (Re)arm the timer for c-ares' next retry/timeout, or disarm it when no
        // queries are outstanding.
        void RearmTimer()
        {
            timeval tv;
            if (ares_timeout(channel_, nullptr, &tv) == nullptr)
            {
                evtimer_del(timer_ev_);
                return;
            }
            evtimer_add(timer_ev_, &tv);
        }

        static void OnTimer(evutil_socket_t, short, void *arg)
        {
            auto *self = static_cast<LibeventAresResolver *>(arg);
            ares_process_fd(self->channel_, ARES_SOCKET_BAD, ARES_SOCKET_BAD);
            self->RearmTimer();
        }

        static void OnFdEvent(evutil_socket_t fd, short what, void *arg)
        {
            LibeventAresResolver *self = static_cast<FdCtx *>(arg)->self;
            // The FdCtx may be freed while c-ares runs; don't touch it afterwards.
            ares_process_fd(self->channel_, (what & EV_READ) ? fd : ARES_SOCKET_BAD,
                            (what & EV_WRITE) ? fd : ARES_SOCKET_BAD);
            self->RearmTimer();
        }

        static void SockStateCb(void *data, ares_socket_t fd, int readable,
                                int writable)
        {
            static_cast<LibeventAresResolver *>(data)->OnSockState(fd, readable != 0,
                                                                   writable != 0);
        }

        void OnSockState(ares_socket_t fd, bool readable, bool writable)
        {
            if (!readable && !writable)
            {
                auto it = fds_.find(fd);
                if (it == fds_.end())
                    return;
                if (it->second.read_ev)
                    event_free(it->second.read_ev);
                if (it->second.write_ev)
                    event_free(it->second.write_ev);
                fds_.erase(it);
                return;
            }
            FdEntry &e = fds_[fd];
            auto sync = [&](bool want, short flag, event *&ev,
                            std::unique_ptr<FdCtx> &ctx)
            {
                if (want && ev == nullptr)
                {
                    ctx.reset(new FdCtx{this, fd});
                    ev = event_new(base_, fd, flag | EV_PERSIST,
                                   &LibeventAresResolver::OnFdEvent, ctx.get());
                    event_add(ev, nullptr);
                }
                else if (!want && ev != nullptr)
                {
                    event_free(ev);
                    ev = nullptr;
                    ctx.reset();
                }
            };
            sync(readable, EV_READ, e.read_ev, e.read_ctx);
            sync(writable, EV_WRITE, e.write_ev, e.write_ctx);
        }

        event_base *base_;
        std::shared_ptr<Executor> executor_;
        ares_channel channel_ = nullptr;
        event *timer_ev_ = nullptr;
        std::map<ares_socket_t, FdEntry> fds_;
    };

    // ---------------------------------------------------------------------------
    // Factory (declared in your header)
    // ---------------------------------------------------------------------------

    std::unique_ptr<IDNSResolver> NewDNSResolver(struct event_base *base, const std::shared_ptr<Executor> &executor)
    {
        if (base == nullptr || executor == nullptr)
            return nullptr;
        auto resolver = std::make_unique<LibeventAresResolver>(base, executor);
        if (!resolver->Init())
            return nullptr;
        return resolver;
    }
}
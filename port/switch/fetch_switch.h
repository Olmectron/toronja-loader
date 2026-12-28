// Files from the net, by https: the console's own ssl service, which knows whom to trust. For the covers (port/direct/cover.h).
#pragma once
#include <functional>
#include <memory>
#include <string>

namespace fetch {

bool online();  // whether the console says it has the internet. It answers at once

// A server's files, one after the other over the same connection as long as it lets
class Https {
public:
    explicit Https(std::function<bool()> go_on);  // go_on: false stops whatever is being waited for
    ~Https();
    // what the server said of it (200: here it is); 0: nothing came, and why
    int get(const std::string &host, const std::string &path, std::string &body, std::string &why);
    // from another thread, once go_on says false: a name being looked up, which doesn't ask it, ends too
    void stop();

private:
    struct In;
    std::unique_ptr<In> in;
};

}  // namespace fetch

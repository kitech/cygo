
set -x 

git clone --depth 1 https://gh-proxy.com/https://github.com/higan-emu/libco.git@e18e09d

# facebook/fishhook @ aadc161 (2021-10-12)
git clone --depth 1 https://gh-proxy.com/https://github.com/facebook/fishhook.git fishhook
git -C fishhook fetch --depth 1 origin aadc161ac3b80db07a9908851839a17ba63a9eb1
git -C fishhook checkout --detach aadc161

# urcu/userspace-rcu @ v0.15.7 (POSIX RCU; Windows 不使用)
git clone --depth 1 https://gh-proxy.com/https://github.com/urcu/userspace-rcu.git userspace-rcu
git -C userspace-rcu fetch --depth 1 origin refs/tags/v0.15.7:refs/tags/v0.15.7
git -C userspace-rcu checkout --detach v0.15.7
# ./configure --prefix="$PWD/build" --disable-shared --enable-static --disable-doc CFLAGS="-fPIC -O2"

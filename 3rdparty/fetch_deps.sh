
set -x 

git clone --depth 1 https://gh-proxy.com/https://github.com/higan-emu/libco.git@e18e09d

# facebook/fishhook @ aadc161 (2021-10-12)
git clone --depth 1 https://gh-proxy.com/https://github.com/facebook/fishhook.git fishhook
git -C fishhook fetch --depth 1 origin aadc161ac3b80db07a9908851839a17ba63a9eb1
git -C fishhook checkout --detach aadc161

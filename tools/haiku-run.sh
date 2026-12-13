#!/bin/sh
ssh haiku 'mkdir -p ~/src/curry' &&
rsync -az --delete --exclude .git --exclude '*.o' --exclude build/ ./ haiku:src/curry/ && ssh haiku "cd ~/src/curry && $*"

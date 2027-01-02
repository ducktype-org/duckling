#!/bin/sh

cargo fmt --all -- --config imports_granularity=Module,group_imports=StdExternalCrate

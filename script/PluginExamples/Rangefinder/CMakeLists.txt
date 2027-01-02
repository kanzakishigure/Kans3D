cmake_minimum_required(VERSION 4.2)
project(Rangefinder LANGUAGES CXX)
find_package(Kans3D CONFIG REQUIRED)
kans_plugin_module(Rangefinder SOURCES Rangefinder.cpp)

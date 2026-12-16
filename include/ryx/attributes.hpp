#ifndef RYX_ATTRIBUTES_HPP
#define RYX_ATTRIBUTES_HPP

#if defined(_MSC_VER)
#  define RYX_NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#else
#  define RYX_NO_UNIQUE_ADDRESS [[no_unique_address]]
#endif

#endif // RYX_ATTRIBUTES_HPP

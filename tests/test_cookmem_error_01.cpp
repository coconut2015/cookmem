/*
 * Copyright (c) 2018-2026 Heng Yuan
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include <iostream>
#include <string>

#include <cookmem.h>
#include "unittest.h"

static int
testError1 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;

    ASSERT_EQ (nullptr, memCtx.allocate (~static_cast<std::size_t> (0)));

    return 0;
}

static int
testError2 ()
{
    try
    {
        cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;

        void* ptr = memCtx.allocate (1000);
        ASSERT_NE (nullptr, ptr);
        memCtx.deallocate (ptr);

        // double free
        memCtx.deallocate (ptr);
    }
    catch (cookmem::Exception& ex)
    {
        ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, ex.getError ());
        ASSERT_NE (nullptr, ex.getMessage ());
        ASSERT_NE (nullptr, ex.getFile ());
        ASSERT_NE (0, ex.getLine ());

        return 0;
    }
    catch (...)
    {
    }

    return 1;
}

/**
 * A double free is detected after the chunk was merged into the free chunk
 * before it, and after the free chunk after it was merged into it.
 */
template<class TreeType>
static int
testDoubleFreeAfterMerge (std::size_t size)
{
    cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, TreeType> memCtx;

    void* first = memCtx.allocate (size);
    void* second = memCtx.allocate (size);
    void* third = memCtx.allocate (size);
    void* fourth = memCtx.allocate (size);
    ASSERT_NE (nullptr, fourth);

    // second is merged into first.
    memCtx.deallocate (first);
    memCtx.deallocate (second);
    try
    {
        memCtx.deallocate (second);
        return 1;
    }
    catch (cookmem::Exception& ex)
    {
        ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, ex.getError ());
    }

    // third is merged into the free chunk before it.  Then fourth is merged
    // with the free chunks on both sides.
    memCtx.deallocate (third);
    memCtx.deallocate (fourth);
    try
    {
        memCtx.deallocate (third);
        return 1;
    }
    catch (cookmem::Exception& ex)
    {
        ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, ex.getError ());
    }
    try
    {
        memCtx.deallocate (fourth);
        return 1;
    }
    catch (cookmem::Exception& ex)
    {
        ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, ex.getError ());
    }

    memCtx.validate ();
    return 0;
}

static int
checkBound (int size)
{
    try
    {
        cookmem::SimpleMemContext<cookmem::MallocArena> memCtx (4);

        void* ptr = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr);
        memset (ptr, 0xff, size + 4);
        memCtx.deallocate (ptr);
    }
    catch (cookmem::Exception& ex)
    {
        ASSERT_EQ (cookmem::MEM_ERROR_PADDING, ex.getError ());

        return 0;
    }
    catch (...)
    {
    }
    return 1;
}

/**
 * When a freed chunk is merged into a small free chunk before it, its old
 * header can be inside the tree node of the merged chunk.  A double free must
 * still be detected.
 */
template<class TreeType>
static int
testDoubleFreeInTreeNode ()
{
    for (std::size_t size = 0; size <= 8 * cookmem::ALLOCATION_ALIGNMENT; size += cookmem::ALLOCATION_ALIGNMENT)
    {
        // The rest of the segment is the designated victim, so the merged
        // chunk goes into a tree.
        cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, TreeType> memCtx;
        void* ptr1 = memCtx.allocate (size);
        void* ptr2 = memCtx.allocate (1000);
        ASSERT_NE (nullptr, memCtx.allocate (16));

        memCtx.deallocate (ptr1);
        memCtx.deallocate (ptr2);
        memCtx.validate ();

        bool thrown = false;
        try
        {
            memCtx.deallocate (ptr2);
        }
        catch (const cookmem::Exception& ex)
        {
            thrown = true;
            ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, ex.getError ());
        }
        ASSERT_EQ (true, thrown);
    }
    return 0;
}

static int
testError3 ()
{
    for (int size = 30000; size < 30030; ++size)
    {
        if (checkBound (size) != 0)
        {
            return 1;
        }
    }
    return 0;
}

static int
testInvalidPaddingSize ()
{
    try
    {
        cookmem::SimpleMemContext<cookmem::MallocArena> memCtx (9);
    }
    catch (cookmem::Exception& ex)
    {
        ASSERT_EQ (cookmem::MEM_ERROR_GENERAL, ex.getError ());
        return 0;
    }
    return 1;
}

/**
 * A logger that records the errors it is given, and returns instead of
 * throwing.
 */
struct RecordingLogger
{
    int                     numErrors = 0;
    void*                   ptr = nullptr;
    cookmem::MemError_et    error = cookmem::MEM_ERROR_GENERAL;
    std::string             message;

    void logGetSegment (void*, std::size_t) { }
    void logFreeSegment (void*, std::size_t) { }
    void logTrimEmptySegments () { }
    void logAllocation (void*, std::size_t, cookmem::MemAllocType_et) { }
    void logReallocation (void*, std::size_t, std::size_t) { }
    void logDeallocation (void*, std::size_t) { }

    void
    logError (void* userPtr, cookmem::MemError_et err, const char* msg,
              const char* = __FILE__, int = __LINE__)
    {
        ++numErrors;
        ptr = userPtr;
        error = err;
        message = msg;
    }
};

typedef cookmem::MemContext<cookmem::MmapArena, RecordingLogger> RecordingContext;

/**
 * The pool reports errors to logError () of its logger, with a message.  It
 * is not safe to go on after an error, so the pool still throws when
 * logError () returns.
 */
static int
testLogError ()
{
    // Double free.
    {
        cookmem::MmapArena arena;
        RecordingLogger logger;
        RecordingContext memCtx (arena, logger);
        void* ptr = memCtx.allocate (100);
        memCtx.deallocate (ptr);
        bool thrown = false;
        try
        {
            memCtx.deallocate (ptr);
        }
        catch (const cookmem::Exception& ex)
        {
            thrown = true;
            ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, ex.getError ());
            ASSERT_EQ (logger.message, std::string (ex.getMessage ()));
        }
        ASSERT_EQ (true, thrown);
        ASSERT_EQ (1, logger.numErrors);
        ASSERT_EQ (ptr, logger.ptr);
        ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, logger.error);
        ASSERT_EQ (std::string ("potentially freeing an unused pointer"), logger.message);
    }

    // Overwritten padding.
    {
        cookmem::MmapArena arena;
        RecordingLogger logger;
        RecordingContext memCtx (arena, logger, cookmem::MAX_PADDING_SIZE);
        char* ptr = static_cast<char*> (memCtx.allocate (10));
        ptr[10] = 0;
        bool thrown = false;
        try
        {
            memCtx.deallocate (ptr);
        }
        catch (const cookmem::Exception& ex)
        {
            thrown = true;
            ASSERT_EQ (cookmem::MEM_ERROR_PADDING, ex.getError ());
        }
        ASSERT_EQ (true, thrown);
        ASSERT_EQ (1, logger.numErrors);
        ASSERT_EQ (static_cast<void*> (ptr), logger.ptr);
        ASSERT_EQ (cookmem::MEM_ERROR_PADDING, logger.error);
        ASSERT_EQ (std::string ("padding byte got modified."), logger.message);
    }

    // Invalid padding size.
    {
        cookmem::MmapArena arena;
        RecordingLogger logger;
        bool thrown = false;
        try
        {
            RecordingContext memCtx (arena, logger, 9);
        }
        catch (const cookmem::Exception& ex)
        {
            thrown = true;
            ASSERT_EQ (cookmem::MEM_ERROR_GENERAL, ex.getError ());
        }
        ASSERT_EQ (true, thrown);
        ASSERT_EQ (1, logger.numErrors);
        ASSERT_EQ (nullptr, logger.ptr);
        ASSERT_EQ (std::string ("padding size cannot exceed 8 bytes."), logger.message);
    }
    return 0;
}

static void
ignoreAllocation (void*, std::size_t)
{
}

/**
 * An overflow can also overwrite the last byte of the chunk, which stores the
 * size.  The pool must detect that, and not use the size.
 *
 * @param   units
 *          the size of the memory in the chunk, in alignment units.
 * @param   value
 *          the value to overwrite the memory with.
 * @param   numErrors
 *          the number of errors that the logger should get.
 * @param   action
 *          called with the context and the pointer.  It must fail.
 */
template<class Action>
static void
checkOverwrittenSize (std::size_t units, unsigned char value, int numErrors, Action action)
{
    cookmem::MmapArena arena;
    RecordingLogger logger;
    RecordingContext memCtx (arena, logger, cookmem::MAX_PADDING_SIZE);
    // Make the overflow reach the end of the chunk.
    const std::size_t usable = units * cookmem::ALLOCATION_ALIGNMENT;
    const std::size_t size = usable - cookmem::MAX_PADDING_SIZE - 1;
    char* ptr = static_cast<char*> (memCtx.allocate (size));
    ASSERT_NE (nullptr, ptr);
    // The next chunk is in use, so the memory has to move to grow.
    ASSERT_NE (nullptr, memCtx.allocate (size));
    ASSERT_EQ (2u, memCtx.forEachAllocation (ignoreAllocation));
    memset (ptr, value, usable);

    bool thrown = false;
    try
    {
        action (memCtx, ptr);
    }
    catch (const cookmem::Exception& ex)
    {
        thrown = true;
        ASSERT_EQ (cookmem::MEM_ERROR_PADDING, ex.getError ());
    }
    ASSERT_EQ (true, thrown);
    ASSERT_EQ (numErrors, logger.numErrors);
    if (numErrors > 0)
    {
        ASSERT_EQ (static_cast<void*> (ptr), logger.ptr);
        ASSERT_EQ (cookmem::MEM_ERROR_PADDING, logger.error);
    }

    // Printing the pool still works.
    memCtx.getPool ().print ();
    ASSERT_EQ (numErrors, logger.numErrors);
}

static int
testOverwrittenSize ()
{
    // The valid values are at least 9, with 8 padding bytes, and at most a
    // few alignment units, also when the chunk is larger than the value.
    const unsigned char values[] = { 0, 1, 8, 'z', 0x7f, 0x80, 0xff };
    const std::size_t sizes[] = { 2, 40 };
    for (std::size_t units : sizes)
    {
        for (unsigned char value : values)
        {
            checkOverwrittenSize (units, value, 1, [] (RecordingContext& memCtx, void* ptr) {
                memCtx.deallocate (ptr);
            });
            checkOverwrittenSize (units, value, 0, [] (RecordingContext& memCtx, void* ptr) {
                memCtx.getSize (ptr);
            });
            checkOverwrittenSize (units, value, 1, [] (RecordingContext& memCtx, void* ptr) {
                memCtx.reallocate (ptr, 5000);
            });
            checkOverwrittenSize (units, value, 1, [] (RecordingContext& memCtx, void* ptr) {
                memCtx.resizeInPlace (ptr, 1);
            });
            checkOverwrittenSize (units, value, 0, [] (RecordingContext& memCtx, void*) {
                memCtx.forEachAllocation (ignoreAllocation);
            });
        }
    }
    return 0;
}

/** A logger that queries the context when it gets an error. */
struct QueryingLogger : public RecordingLogger
{
    typedef cookmem::MemContext<cookmem::MmapArena, QueryingLogger> Context;

    Context*    context = nullptr;
    int         numFailedQueries = 0;

    void
    logError (void* userPtr, cookmem::MemError_et err, const char* msg, const char* file, int line)
    {
        RecordingLogger::logError (userPtr, err, msg, file, line);
        context->getPool ().print ();
        try
        {
            context->getSize (userPtr);
        }
        catch (const cookmem::Exception&)
        {
            ++numFailedQueries;
        }
        try
        {
            context->forEachAllocation (ignoreAllocation);
        }
        catch (const cookmem::Exception&)
        {
            ++numFailedQueries;
        }
    }
};

/**
 * Resizing in place writes the padding again for the new size, so it must
 * check the old padding first.
 */
static int
testPaddingResizeInPlace ()
{
    const std::size_t size = 100;
    // In the same chunk, into the free memory after it, with and without a
    // tail that is split off.
    const std::size_t newSizes[] = { size - 1, size, size + 1, 1, 200, 60000 };
    for (std::size_t newSize : newSizes)
    {
        for (std::size_t offset = 0; offset <= cookmem::MAX_PADDING_SIZE; ++offset)
        {
            RecordingLogger logger;
            cookmem::MmapArena arena;
            RecordingContext memCtx (arena, logger, cookmem::MAX_PADDING_SIZE);
            char* ptr = static_cast<char*> (memCtx.allocate (size));
            ASSERT_NE (nullptr, ptr);
            memset (ptr, 'x', size);

            // The last round has no overflow, and must not report one.
            const bool overflow = offset < cookmem::MAX_PADDING_SIZE;
            if (overflow)
            {
                ptr[size + offset] = 'x';
            }
            bool thrown = false;
            try
            {
                ASSERT_EQ (true, memCtx.resizeInPlace (ptr, newSize));
            }
            catch (const cookmem::Exception& ex)
            {
                thrown = true;
                ASSERT_EQ (cookmem::MEM_ERROR_PADDING, ex.getError ());
                ASSERT_EQ (true, ptr == logger.ptr);
                // Nothing was changed.
                ASSERT_EQ (size, memCtx.getSize (ptr));
            }
            ASSERT_EQ (overflow, thrown);
            if (!overflow)
            {
                ASSERT_EQ (newSize, memCtx.getSize (ptr));
                memCtx.deallocate (ptr);
            }
        }
    }
    return 0;
}

/** The queries must not report the same error to the logger again. */
static int
testQueryInLogError ()
{
    cookmem::MmapArena arena;
    QueryingLogger logger;
    QueryingLogger::Context memCtx (arena, logger, cookmem::MAX_PADDING_SIZE);
    logger.context = &memCtx;

    const std::size_t usable = 2 * cookmem::ALLOCATION_ALIGNMENT;
    void* ptr = memCtx.allocate (usable - cookmem::MAX_PADDING_SIZE - 1);
    ASSERT_NE (nullptr, ptr);
    memset (ptr, 'z', usable);
    bool thrown = false;
    try
    {
        memCtx.deallocate (ptr);
    }
    catch (const cookmem::Exception& ex)
    {
        thrown = true;
        ASSERT_EQ (cookmem::MEM_ERROR_PADDING, ex.getError ());
    }
    ASSERT_EQ (true, thrown);
    ASSERT_EQ (1, logger.numErrors);
    ASSERT_EQ (2, logger.numFailedQueries);
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testError1 ());
        ASSERT_EQ (0, testError2 ());
        // Small chunks, and large chunks merged in a tree or in the dv.
        ASSERT_EQ (0, testDoubleFreeAfterMerge<cookmem::PtrRBTree> (100));
        ASSERT_EQ (0, testDoubleFreeAfterMerge<cookmem::PtrRBTree> (1000));
        ASSERT_EQ (0, testDoubleFreeAfterMerge<cookmem::PtrAVLTree> (1000));
        ASSERT_EQ (0, testDoubleFreeInTreeNode<cookmem::PtrRBTree> ());
        ASSERT_EQ (0, testDoubleFreeInTreeNode<cookmem::PtrAVLTree> ());
        ASSERT_EQ (0, testError3 ());
        ASSERT_EQ (0, testInvalidPaddingSize ());
        ASSERT_EQ (0, testLogError ());
        ASSERT_EQ (0, testOverwrittenSize ());
        ASSERT_EQ (0, testPaddingResizeInPlace ());
        ASSERT_EQ (0, testQueryInLogError ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}

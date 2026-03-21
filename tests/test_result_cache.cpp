#include <gtest/gtest.h>
#include "pipeline/LatestResultCache.h"

TEST(LatestResultCacheTest, UpdateAndGet) {
    LatestResultCache cache(1);
    
    // initially empty
    InferResultPtr res = cache.get(0);
    EXPECT_EQ(res, nullptr);

    // update with a valid result
    auto new_res = std::make_shared<InferResult>();
    new_res->seq = 1;
    new_res->detections.push_back({0, 0, 10, 10, 0.9, 1, "test"}); // mock object

    cache.update(0, new_res);

    // get it back
    InferResultPtr out_res = cache.get(0);
    EXPECT_NE(out_res, nullptr);
    EXPECT_EQ(out_res->seq, 1);
    EXPECT_EQ(out_res->detections.size(), 1);

    // clear it
    cache.update(0, nullptr);
    EXPECT_EQ(cache.get(0), nullptr);
}

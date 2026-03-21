#include <gtest/gtest.h>
#include <thread>
#include <vector>
#include "common/SharedQueue.h"

TEST(SharedQueueTest, BasicPushPop) {
    SharedQueue<int> queue(5);
    EXPECT_EQ(queue.size(), 0);

    EXPECT_TRUE(queue.push_or_drop(1));
    EXPECT_TRUE(queue.push_or_drop(2));
    EXPECT_EQ(queue.size(), 2);

    auto val1 = queue.pop_wait(10);
    EXPECT_TRUE(val1.has_value());
    EXPECT_EQ(val1.value(), 1);
    EXPECT_EQ(queue.size(), 1);

    auto val2 = queue.pop_wait(10);
    EXPECT_TRUE(val2.has_value());
    EXPECT_EQ(val2.value(), 2);
    EXPECT_EQ(queue.size(), 0);
}

TEST(SharedQueueTest, LimitCapacity) {
    SharedQueue<int> queue(2);
    EXPECT_TRUE(queue.push_or_drop(1));
    EXPECT_TRUE(queue.push_or_drop(2));
    EXPECT_FALSE(queue.push_or_drop(3)); // Should drop the oldest frame (1) and return false
    EXPECT_EQ(queue.size(), 2);
    
    // Check if the oldest was dropped: it should contain (2, 3)
    EXPECT_EQ(queue.pop_wait(10).value_or(0), 2);
    EXPECT_EQ(queue.pop_wait(10).value_or(0), 3);
}

TEST(SharedQueueTest, ClearAndQuit) {
    SharedQueue<int> queue(5);
    queue.push_or_drop(1);
    queue.push_or_drop(2);

    queue.notify_stop();
    // After notify_stop, push still technically works into queue but usually threads quit.
    // However pop_wait returns valid values until empty, then nullopt.
    EXPECT_TRUE(queue.pop_wait(10).has_value());
    EXPECT_TRUE(queue.pop_wait(10).has_value());
    EXPECT_FALSE(queue.pop_wait(10).has_value());
}

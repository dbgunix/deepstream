#include <gtest/gtest.h>
#include <vector>
#include "rknn/YoloPostprocess.h"

TEST(YoloPostprocessTest, RestoreCoords) {
    std::vector<DetectBox> boxes = {
        {10, 10, 110, 110, 0.9f, 0, "person"}
    };
    
    // Suppose scale is 0.5, pad_x is 0, pad_y is 10
    // Then original x = x / 0.5 = 20, 220
    // original y = (y - 10) / 0.5 = 0, 200
    YoloPostprocess::restore_coords(boxes, 0.5f, 0, 10, 1920, 1080);

    EXPECT_EQ(boxes.size(), 1);
    EXPECT_FLOAT_EQ(boxes[0].x1, 20.f);
    EXPECT_FLOAT_EQ(boxes[0].y1, 0.f);
    EXPECT_FLOAT_EQ(boxes[0].x2, 220.f);
    EXPECT_FLOAT_EQ(boxes[0].y2, 200.f);
}

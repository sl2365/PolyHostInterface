#include "../DirectionalJump.h"
#include <cassert>
#include <vector>
#include <utility>
#include <iostream>

int pick(const std::vector<std::pair<int,int>>& points, int x, int y, int dx, int dy, float tolerance = 10)
{
    phi::DirectionalJumpChoice c;
    for (int i = 0; i < int(points.size()); ++i)
        c.consider(i, points[i].first, points[i].second, x, y, dx, dy, tolerance);
    return c.index;
}

int main()
{
    const std::vector<std::pair<int,int>> grid = {{0,0},{40,0},{80,0},{0,40},{40,40},{80,40},{0,80},{40,80},{80,80}};
    assert(pick(grid,40,40,1,0)==5);
    assert(pick(grid,40,40,-1,0)==3);
    assert(pick(grid,40,40,0,1)==7);
    assert(pick(grid,40,40,0,-1)==1);
    assert(pick(grid,0,0,1,0)==1);
    assert(pick(grid,40,0,1,0)==2);
    assert(pick(grid,80,0,1,0)==-1);
    assert(pick(grid,0,0,-1,0)==-1);
    assert(pick(grid,0,0,0,-1)==-1);
    assert(pick(grid,80,80,0,1)==-1);
    assert(pick({{0,0},{30,30},{90,4}},0,0,1,0)==2);
    assert(pick({{0,0},{30,30},{5,70}},0,0,1,0)==1);
    assert(pick({{0,0},{5,70}},0,0,1,0)==-1);
    assert(pick({{0,0},{0,0}},0,0,1,0)==-1);
    assert(pick({{40,40},{80,40},{120,40}},55,40,1,0)==1);
    assert(pick({{40,40},{80,40},{120,40}},55,40,-1,0)==0);
    assert(pick({},0,0,1,0)==-1);
    assert(pick({{-30,-30},{-10,-30}},-30,-30,1,0)==1);
    std::cout << "Directional jump tests passed\n";
}

/** The number of an invocation, counted along x and then y, so a dispatch too large for one axis is spread over two. */
uint invocation_index()
{
    return gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * gl_NumWorkGroups.x * gl_WorkGroupSize.x;
}

/** As invocation_index, for a kernel that gives each row a workgroup. */
uint workgroup_index()
{
    return gl_WorkGroupID.x + gl_WorkGroupID.y * gl_NumWorkGroups.x;
}

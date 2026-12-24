def unittest(data_path, temp_path):
    import imu_features
    from array import array

    # Flat 1 g with a 3-sample +12 m/s^2 spike every 50 samples: 5 steps.
    n = 250
    ax = [0.0] * n
    ay = [0.0] * n
    az = [9.80665] * n
    for p in range(25, n, 50):
        for i in range(p, p + 3):
            az[i] += 12.0

    if imu_features.count_steps(ax, ay, az) != 5:
        return False

    # array('f') (ulab-style buffer) must agree with the list path.
    f = array("f", az)
    if imu_features.count_steps(array("f", ax), array("f", ay), f) != 5:
        return False

    # min_distance drops the in-between spikes (25, 125, 225 are 100 apart).
    if imu_features.count_steps(ax, ay, az, min_distance=100) != 3:
        return False

    # A threshold above the signal finds nothing.
    if imu_features.count_steps(ax, ay, az, threshold=100.0) != 0:
        return False

    # Too short -> 0; shortest sequence wins.
    if imu_features.count_steps([0.0, 0.0], [0.0, 0.0], [9.8, 9.8]) != 0:
        return False
    if imu_features.count_steps(ax, ay, az[:20]) != 0:
        return False

    return True
